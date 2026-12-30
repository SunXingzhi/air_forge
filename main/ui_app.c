/**
 * @file ui_app.c
 * 实机 LVGL 接入：P169H002 显示 flush、CST816T 触摸 indev、传感器快照绑定。
 *
 * UI 任务独占 LVGL 调用；传感器数据经 sensor_service_get() 每秒读取一次，
 * 通过 ui_state_set_sensor() 写入。无有效返回时写入 0。
 */

#include "ui_app.h"

#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "board_pins.h"
#include "controls.h"
#include "cst816.h"
#include "driver/spi_master.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lcd.h"
#include "lcd_init.h"
#include "lvgl.h"
#include "sensor_service.h"
#include "ui.h"
#include "ui_state.h"

static const char *TAG = "UI_APP";

/* 局部绘制缓冲：240 x 20 RGB565，约 9.6 KB，内部 DMA 可用 RAM */
#define UI_DRAW_BUF_LINES 20
#define UI_DRAW_BUF_PIXELS (BSP_LCD_H_RES * UI_DRAW_BUF_LINES)

/* SPI 单次传输上限 4096 字节 = 2048 像素 */
#define LCD_FLUSH_CHUNK_PIXELS 2048

static uint16_t s_draw_buf[UI_DRAW_BUF_PIXELS];
static uint16_t s_flush_buf[LCD_FLUSH_CHUNK_PIXELS];

static uint32_t ui_tick_cb(void)
{
	return (uint32_t)(esp_timer_get_time() / 1000);
}

/**
 * 将 LVGL 的 RGB565 像素区写入 ST7789。
 * LVGL 像素为 MCU 小端，面板要求高字节在前，发送前做字节交换。
 */
static void lcd_flush_area(const lv_area_t *area, const uint8_t *px_map)
{
	const uint16_t *pixels = (const uint16_t *)px_map;
	uint32_t total = (uint32_t)lv_area_get_width(area) *
			 (uint32_t)lv_area_get_height(area);

	LCD_Address_Set((uint16_t)area->x1, (uint16_t)area->y1,
			(uint16_t)area->x2, (uint16_t)area->y2);
	LCD_DC_Set();

	uint32_t offset = 0;
	while (offset < total) {
		uint32_t chunk = total - offset;
		if (chunk > LCD_FLUSH_CHUNK_PIXELS) {
			chunk = LCD_FLUSH_CHUNK_PIXELS;
		}

		for (uint32_t i = 0; i < chunk; ++i) {
			uint16_t px = pixels[offset + i];
			s_flush_buf[i] = (uint16_t)((px >> 8) | (px << 8));
		}

		spi_transaction_t t;
		memset(&t, 0, sizeof(t));
		t.length = chunk * 16;
		t.tx_buffer = s_flush_buf;
		esp_err_t ret = spi_device_polling_transmit(spi, &t);
		if (ret != ESP_OK) {
			ESP_LOGE(TAG, "lcd flush spi failed: %s",
				 esp_err_to_name(ret));
			break;
		}
		offset += chunk;
	}
}

static void disp_flush_cb(lv_display_t *disp, const lv_area_t *area,
			  uint8_t *px_map)
{
	lcd_flush_area(area, px_map);
	lv_display_flush_ready(disp);
}

static void touch_read_cb(lv_indev_t *indev, lv_indev_data_t *data)
{
	(void)indev;
	cst816_touch_t touch = {0};

	if (cst816_read_touch(&touch) == ESP_OK && touch.pressed) {
		data->point.x = touch.x;
		data->point.y = touch.y;
		data->state = LV_INDEV_STATE_PRESSED;
	} else {
		data->state = LV_INDEV_STATE_RELEASED;
	}
}

static void ui_update_sensors(void)
{
	sensor_snapshot_t snap;
	if (sensor_service_get(&snap) == ESP_OK) {
		ui_state_set_sensor(snap.pm_valid, snap.pm_ug_m3,
				    snap.voc_valid, snap.voc_ppm);
	} else {
		ui_state_set_sensor(false, 0.0f, false, 0.0f);
	}
}

static const char *control_button_name(control_button_t button)
{
	switch (button) {
	case CONTROL_BTN_SW3:
		return "SW3";
	case CONTROL_BTN_SW4:
		return "SW4";
	case CONTROL_BTN_SW5:
		return "SW5";
	case CONTROL_BTN_SW6:
		return "SW6";
	case CONTROL_BTN_KNOB:
		return "KNOB";
	default:
		return "?";
	}
}

/**
 * 取出并分发物理控件事件（仅在 UI 任务中调用，保证 LVGL 线程安全）。
 * 当前绑定：SW3 = 功能键（风量循环），SW4 = 电源键（短按息屏/唤醒、长按关机确认）；
 * SW5/SW6/旋钮/旋钮按压先打印日志，待确定页面功能后再绑定。
 */
static void ui_handle_controls(void)
{
	control_event_t ev;
	while (controls_poll(&ev)) {
		switch (ev.type) {
		case CONTROL_EVT_BUTTON_SHORT:
			ESP_LOGI(TAG, "button %s short", control_button_name(ev.button));
			if (ev.button == CONTROL_BTN_SW3) {
				ui_key_fn();
			} else if (ev.button == CONTROL_BTN_SW4) {
				ui_key_power_short();
			}
			break;
		case CONTROL_EVT_BUTTON_LONG:
			ESP_LOGI(TAG, "button %s long", control_button_name(ev.button));
			if (ev.button == CONTROL_BTN_SW4) {
				ui_key_power_long();
			}
			break;
		case CONTROL_EVT_ENCODER_STEP:
			ESP_LOGI(TAG, "encoder step %+d", (int)ev.value);
			break;
		default:
			break;
		}
	}
}

static void ui_task(void *arg)
{
	(void)arg;

	LCD_Init();
	LCD_Fill(0, 0, LCD_W - 1, LCD_H - 1, BLACK);

	esp_err_t touch_err = cst816_init();
	if (touch_err != ESP_OK) {
		ESP_LOGE(TAG, "touch init failed: %s",
			 esp_err_to_name(touch_err));
	}
	LCD_Backlight(true);

	lv_init();
	lv_tick_set_cb(ui_tick_cb);

	lv_display_t *disp = lv_display_create(LCD_W, LCD_H);
	lv_display_set_color_format(disp, LV_COLOR_FORMAT_RGB565);
	lv_display_set_buffers(disp, s_draw_buf, NULL, sizeof(s_draw_buf),
			       LV_DISPLAY_RENDER_MODE_PARTIAL);
	lv_display_set_flush_cb(disp, disp_flush_cb);

	lv_indev_t *indev = lv_indev_create();
	lv_indev_set_type(indev, LV_INDEV_TYPE_POINTER);
	lv_indev_set_read_cb(indev, touch_read_cb);

	ui_init();
	ui_update_sensors();

	esp_err_t ctrl_err = controls_init();
	if (ctrl_err != ESP_OK) {
		ESP_LOGE(TAG, "controls init failed: %s", esp_err_to_name(ctrl_err));
	}

	ESP_LOGI(TAG, "LVGL UI started (%dx%d)", LCD_W, LCD_H);

	int64_t last_sensor_us = esp_timer_get_time();
	while (true) {
		ui_handle_controls();

		uint32_t wait_ms = lv_timer_handler();
		if (wait_ms < 5) {
			wait_ms = 5;
		} else if (wait_ms > 20) {
			wait_ms = 20;
		}

		int64_t now_us = esp_timer_get_time();
		if (now_us - last_sensor_us >= 1000000LL) {
			ui_update_sensors();
			last_sensor_us = now_us;
		}

		vTaskDelay(pdMS_TO_TICKS(wait_ms));
	}
}

void ui_app_start(void)
{
	BaseType_t ok = xTaskCreatePinnedToCore(ui_task, "ui_app", 8192, NULL,
						5, NULL, 0);
	if (ok != pdPASS) {
		ESP_LOGE(TAG, "create ui_app task failed");
	}
}
