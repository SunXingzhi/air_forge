#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

/*
 * 人机控件驱动：4 个独立按键（SW3~SW6）+ 1 个 EC11 旋转编码器（A/B/按压）。
 *
 * 特性：
 *   - 按键 10 ms 扫描、30 ms 消抖，低电平有效（内部上拉）；
 *   - 短按在消抖后的释放沿触发；长按按住达到 3 s 时触发一次，释放后不再触发短按；
 *   - EC11 A/B 用双边沿中断做正交解码，按规格每格跳变数（默认 2）产生一次步进事件，
 *     value > 0 为顺时针、value < 0 为逆时针；
 *   - 事件进入内部队列，由 UI/业务任务通过 controls_poll() 非阻塞取出，
 *     不在中断或扫描任务里直接调用 UI，保证 LVGL 线程安全。
 */

/* 按键编号：4 个独立按键 + EC11 按压开关 */
typedef enum {
	CONTROL_BTN_SW3 = 0,
	CONTROL_BTN_SW4,
	CONTROL_BTN_SW5,
	CONTROL_BTN_SW6,
	CONTROL_BTN_KNOB,
	CONTROL_BTN_COUNT
} control_button_t;

/* 控件事件类型 */
typedef enum {
	CONTROL_EVT_BUTTON_SHORT = 0, /* 短按：释放时触发（按住时间 < 长按阈值） */
	CONTROL_EVT_BUTTON_LONG,      /* 长按：按住达到 CONTROL_LONG_PRESS_MS 时触发一次 */
	CONTROL_EVT_ENCODER_STEP,     /* 旋钮转过一格：value=+1 顺时针 / -1 逆时针 */
} control_event_type_t;

typedef struct {
	control_event_type_t type;
	control_button_t button; /* 按键事件为对应按键；旋钮事件为 CONTROL_BTN_KNOB */
	int8_t value;            /* 旋钮步数；按键事件恒为 0 */
} control_event_t;

#define CONTROL_LONG_PRESS_MS 3000
#define CONTROL_DEBOUNCE_MS   30

/*
 * EC11 每格对应的 A/B 状态跳变数。
 * 本板 EC11L1525G01 规格为 30 定位 / 15 脉冲（每圈 15 个完整周期、30 个定位），
 * 即每转一格产生 2 次状态跳变；若换成 20 定位/20 脉冲的 EC11 改为 4。
 */
#define CONTROL_EC11_TRANSITIONS_PER_STEP 2

/**
 * 初始化并启动控件扫描任务。
 *
 * 配置按键/编码器 GPIO、安装编码器双边沿中断、创建事件队列与 10 ms 扫描任务。
 * 上电时已按下的按键不会被误报为事件。
 *
 * @return ESP_OK 已启动或已启动过；GPIO/中断/内存错误时透传或返回 ESP_ERR_NO_MEM。
 * 调用上下文：任务上下文，只调用一次；不可在 ISR 中调用。
 */
esp_err_t controls_init(void);

/**
 * 非阻塞取出一条控件事件。
 *
 * @param out 输出事件，不可为 NULL。
 * @return true 取到事件；false 队列为空或未初始化。
 * 调用上下文：任意任务上下文（通常为 UI 任务循环）。
 */
bool controls_poll(control_event_t *out);
