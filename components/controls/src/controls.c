#include "controls.h"

#include <stddef.h>

#include "board_pins.h"
#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"

static const char *TAG = "CONTROLS";

#define CONTROLS_TASK_STACK      3072
#define CONTROLS_TASK_PRIORITY   4
#define CONTROLS_TASK_CORE       0
#define CONTROLS_SCAN_PERIOD_MS  10
#define CONTROLS_QUEUE_LEN       32

/* 按键表顺序与 control_button_t 一致：SW3~SW6 + EC11 按压开关 */
static const int k_button_gpio[CONTROL_BTN_COUNT] = {
	BSP_BTN_SW3_GPIO,
	BSP_BTN_SW4_GPIO,
	BSP_BTN_SW5_GPIO,
	BSP_BTN_SW6_GPIO,
	BSP_EC11_SW_GPIO,
};

typedef struct {
	bool raw_pressed;    /* 最近一次采样值（未消抖） */
	bool stable_pressed; /* 消抖后的稳定状态 */
	bool long_sent;      /* 本次按下是否已经上报过长按 */
	int64_t raw_change_ms; /* raw_pressed 最近一次变化的时间 */
	int64_t press_ms;      /* 稳定按下的起始时间 */
} button_state_t;

static button_state_t s_buttons[CONTROL_BTN_COUNT];
static QueueHandle_t s_queue = NULL;
static TaskHandle_t s_task = NULL;
static bool s_started = false;

/*
 * 编码器正交解码状态表，索引 = (prev << 2) | cur，cur = (A << 1) | B。
 * 有效跳变顺序 0→1→3→2→0 记为 +1（顺时针），反向为 -1，其余为 0。
 */
static const int8_t k_enc_table[16] = {
	0,  1, -1,  0,
	-1, 0,  0,  1,
	1,  0,  0, -1,
	0, -1,  1,  0,
};

static portMUX_TYPE s_enc_mux = portMUX_INITIALIZER_UNLOCKED;
static volatile uint8_t s_enc_prev_state = 0;
static volatile int32_t s_enc_transitions = 0; /* 中断累计的跳变数，任务取走并清零 */
static int32_t s_enc_accum = 0;                /* 尚未凑满一格的跳变余数 */

static int64_t controls_now_ms(void)
{
	return esp_timer_get_time() / 1000;
}

/**
 * 编码器 A/B 双边沿中断：只更新正交状态和跳变计数，不做日志/阻塞操作。
 */
static void IRAM_ATTR encoder_isr(void *arg)
{
	(void)arg;

	uint8_t a = gpio_get_level(BSP_EC11_A_GPIO) ? 1u : 0u;
	uint8_t b = gpio_get_level(BSP_EC11_B_GPIO) ? 1u : 0u;
	uint8_t cur = (uint8_t)((a << 1) | b);

	portENTER_CRITICAL_ISR(&s_enc_mux);
	uint8_t prev = s_enc_prev_state;
	if (cur != prev) {
		s_enc_transitions += k_enc_table[(prev << 2) | cur];
		s_enc_prev_state = cur;
	}
	portEXIT_CRITICAL_ISR(&s_enc_mux);
}

/**
 * 单个按键的消抖与短按/长按判定。
 * @param idx 按键下标；@param now_ms 当前毫秒时间戳。
 */
static void button_scan(int idx, int64_t now_ms)
{
	button_state_t *b = &s_buttons[idx];
	bool raw = (gpio_get_level(k_button_gpio[idx]) == BSP_BTN_ACTIVE_LEVEL);

	if (raw != b->raw_pressed) {
		b->raw_pressed = raw;
		b->raw_change_ms = now_ms;
	}

	/* 电平稳定超过消抖时间才更新稳定状态 */
	if ((now_ms - b->raw_change_ms) >= CONTROL_DEBOUNCE_MS &&
	    b->stable_pressed != b->raw_pressed) {
		b->stable_pressed = b->raw_pressed;
		if (b->stable_pressed) {
			b->press_ms = now_ms;
			b->long_sent = false;
		} else if (!b->long_sent) {
			/* 未触发过长按的释放沿算短按 */
			control_event_t ev = {
				.type = CONTROL_EVT_BUTTON_SHORT,
				.button = (control_button_t)idx,
				.value = 0,
			};
			xQueueSend(s_queue, &ev, 0);
		}
	}

	/* 按住达到长按阈值时立即上报一次 */
	if (b->stable_pressed && !b->long_sent &&
	    (now_ms - b->press_ms) >= CONTROL_LONG_PRESS_MS) {
		b->long_sent = true;
		control_event_t ev = {
			.type = CONTROL_EVT_BUTTON_LONG,
			.button = (control_button_t)idx,
			.value = 0,
		};
		xQueueSend(s_queue, &ev, 0);
	}
}

/**
 * 把中断累计的编码器跳变数换算为步进事件（每格 CONTROL_EC11_TRANSITIONS_PER_STEP 次跳变）。
 */
static void encoder_scan(void)
{
	portENTER_CRITICAL(&s_enc_mux);
	int32_t transitions = s_enc_transitions;
	s_enc_transitions = 0;
	portEXIT_CRITICAL(&s_enc_mux);

	s_enc_accum += transitions;
	int32_t steps = s_enc_accum / CONTROL_EC11_TRANSITIONS_PER_STEP;
	if (steps == 0) {
		return;
	}
	s_enc_accum -= steps * CONTROL_EC11_TRANSITIONS_PER_STEP;

	if (steps > 127) {
		steps = 127;
	} else if (steps < -127) {
		steps = -127;
	}

	control_event_t ev = {
		.type = CONTROL_EVT_ENCODER_STEP,
		.button = CONTROL_BTN_KNOB,
		.value = (int8_t)steps,
	};
	xQueueSend(s_queue, &ev, 0);
}

static void controls_task(void *arg)
{
	(void)arg;

	TickType_t last_wake = xTaskGetTickCount();
	while (true) {
		int64_t now_ms = controls_now_ms();
		for (int i = 0; i < CONTROL_BTN_COUNT; ++i) {
			button_scan(i, now_ms);
		}
		encoder_scan();
		xTaskDelayUntil(&last_wake, pdMS_TO_TICKS(CONTROLS_SCAN_PERIOD_MS));
	}
}

esp_err_t controls_init(void)
{
	if (s_started) {
		return ESP_OK;
	}

	s_queue = xQueueCreate(CONTROLS_QUEUE_LEN, sizeof(control_event_t));
	if (s_queue == NULL) {
		ESP_LOGE(TAG, "create event queue failed");
		return ESP_ERR_NO_MEM;
	}

	/* 4 个按键 + 旋钮按压：输入、内部上拉、轮询消抖 */
	gpio_config_t btn_cfg = {
		.pin_bit_mask = 0,
		.mode = GPIO_MODE_INPUT,
		.pull_up_en = GPIO_PULLUP_ENABLE,
		.pull_down_en = GPIO_PULLDOWN_DISABLE,
		.intr_type = GPIO_INTR_DISABLE,
	};
	for (int i = 0; i < CONTROL_BTN_COUNT; ++i) {
		btn_cfg.pin_bit_mask |= (1ULL << k_button_gpio[i]);
	}
	esp_err_t err = gpio_config(&btn_cfg);
	if (err != ESP_OK) {
		ESP_LOGE(TAG, "button gpio config failed: %s", esp_err_to_name(err));
		vQueueDelete(s_queue);
		s_queue = NULL;
		return err;
	}

	/* EC11 A/B：输入、内部上拉、双边沿中断 */
	gpio_config_t enc_cfg = {
		.pin_bit_mask = (1ULL << BSP_EC11_A_GPIO) | (1ULL << BSP_EC11_B_GPIO),
		.mode = GPIO_MODE_INPUT,
		.pull_up_en = GPIO_PULLUP_ENABLE,
		.pull_down_en = GPIO_PULLDOWN_DISABLE,
		.intr_type = GPIO_INTR_ANYEDGE,
	};
	err = gpio_config(&enc_cfg);
	if (err != ESP_OK) {
		ESP_LOGE(TAG, "encoder gpio config failed: %s", esp_err_to_name(err));
		vQueueDelete(s_queue);
		s_queue = NULL;
		return err;
	}

	/* 读取上电初始状态，避免按键已按下被误报为一次事件 */
	int64_t now_ms = controls_now_ms();
	for (int i = 0; i < CONTROL_BTN_COUNT; ++i) {
		bool raw = (gpio_get_level(k_button_gpio[i]) == BSP_BTN_ACTIVE_LEVEL);
		s_buttons[i] = (button_state_t){
			.raw_pressed = raw,
			.stable_pressed = raw,
			.long_sent = false,
			.raw_change_ms = now_ms,
			.press_ms = now_ms,
		};
	}

	uint8_t a = gpio_get_level(BSP_EC11_A_GPIO) ? 1u : 0u;
	uint8_t b = gpio_get_level(BSP_EC11_B_GPIO) ? 1u : 0u;
	s_enc_prev_state = (uint8_t)((a << 1) | b);
	s_enc_transitions = 0;
	s_enc_accum = 0;

	err = gpio_install_isr_service(0);
	if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
		ESP_LOGE(TAG, "install gpio isr service failed: %s", esp_err_to_name(err));
		vQueueDelete(s_queue);
		s_queue = NULL;
		return err;
	}

	err = gpio_isr_handler_add(BSP_EC11_A_GPIO, encoder_isr, NULL);
	if (err == ESP_OK) {
		err = gpio_isr_handler_add(BSP_EC11_B_GPIO, encoder_isr, NULL);
	}
	if (err != ESP_OK) {
		ESP_LOGE(TAG, "encoder isr handler add failed: %s", esp_err_to_name(err));
		gpio_isr_handler_remove(BSP_EC11_A_GPIO);
		vQueueDelete(s_queue);
		s_queue = NULL;
		return err;
	}

	if (xTaskCreatePinnedToCore(controls_task, "controls", CONTROLS_TASK_STACK, NULL,
	                            CONTROLS_TASK_PRIORITY, &s_task,
	                            CONTROLS_TASK_CORE) != pdPASS) {
		ESP_LOGE(TAG, "create controls task failed");
		gpio_isr_handler_remove(BSP_EC11_A_GPIO);
		gpio_isr_handler_remove(BSP_EC11_B_GPIO);
		vQueueDelete(s_queue);
		s_queue = NULL;
		return ESP_ERR_NO_MEM;
	}

	s_started = true;
	ESP_LOGI(TAG,
	         "started: SW3=GPIO%d SW4=GPIO%d SW5=GPIO%d SW6=GPIO%d | EC11 A=GPIO%d B=GPIO%d SW=GPIO%d",
	         BSP_BTN_SW3_GPIO, BSP_BTN_SW4_GPIO, BSP_BTN_SW5_GPIO, BSP_BTN_SW6_GPIO,
	         BSP_EC11_A_GPIO, BSP_EC11_B_GPIO, BSP_EC11_SW_GPIO);
	return ESP_OK;
}

bool controls_poll(control_event_t *out)
{
	if (out == NULL || s_queue == NULL) {
		return false;
	}
	return xQueueReceive(s_queue, out, 0) == pdTRUE;
}
