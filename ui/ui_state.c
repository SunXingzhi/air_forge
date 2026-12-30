/**
 * @file ui_state.c
 * 桌面仿真用的数据模型：传感器读数、滤芯寿命、运行时长。
 */

#include "ui_state.h"

#include <math.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

ui_state_t g_ui;

void ui_state_init(void) {
	memset(&g_ui, 0, sizeof(g_ui));

	g_ui.powered = true;
	g_ui.fan = UI_FAN_STOP;
	g_ui.filter_pct[UI_FILTER_MESH] = 82;
	g_ui.filter_pct[UI_FILTER_MEDIA] = 54;
	g_ui.filter_pct[UI_FILTER_CARBON_A] = 31;
	g_ui.filter_pct[UI_FILTER_CARBON_B] = 12;

	/* 传感器数据未收到前保持 0，由 ui_state_set_sensor() 写入真实读数 */
	g_ui.pm_ok = false;
	g_ui.voc_ok = false;
	g_ui.warmup_sec = 0;

	g_ui.pm_before = 0.0f;
	g_ui.pm_after = 0.0f;
	g_ui.voc_before = 0.0f;
	g_ui.voc_after = 0.0f;

	g_ui.brightness = 1;
	g_ui.screen_off_sec = 60;
	g_ui.voc_unit = 0;
	g_ui.theme_stone = true;

	g_ui.hist_len = UI_HISTORY_LEN;
	g_ui.hist_pos = 0;
}

void ui_state_set_sensor(bool pm_valid, float pm_ug_m3, bool voc_valid,
			 float voc_ppm) {
	bool pm_ok = pm_valid && isfinite(pm_ug_m3) && pm_ug_m3 >= 0.0f;
	bool voc_ok = voc_valid && isfinite(voc_ppm) && voc_ppm >= 0.0f;

	float pm = pm_ok ? pm_ug_m3 : 0.0f;
	float voc = voc_ok ? voc_ppm : 0.0f;

	g_ui.pm_ok = pm_ok;
	g_ui.voc_ok = voc_ok;
	/* 当前硬件只有单套传感器，处理前/处理后均显示同一路传感器读数 */
	g_ui.pm_before = pm;
	g_ui.pm_after = pm;
	g_ui.voc_before = voc;
	g_ui.voc_after = voc;
}

const char *ui_fan_name(ui_fan_t fan) {
	switch (fan) {
		case UI_FAN_LOW:
			return "弱";
		case UI_FAN_MID:
			return "中";
		case UI_FAN_HIGH:
			return "强";
		case UI_FAN_AUTO:
			return "自动";
		default:
			return "停止";
	}
}

int ui_fan_effective(void) {
	if (g_ui.fan != UI_FAN_AUTO) {
		return (int)g_ui.fan;
	}

	/* 自动档占位算法：按处理后 PM2.5 分档，后续由风机控制策略替换 */
	if (g_ui.pm_after >= 75.0f)
		return UI_FAN_HIGH;
	if (g_ui.pm_after >= 35.0f)
		return UI_FAN_MID;
	if (g_ui.pm_after >= 15.0f)
		return UI_FAN_LOW;
	return UI_FAN_STOP;
}

int ui_efficiency_pct(void) {
	if (g_ui.pm_before <= 0.1f || ui_fan_effective() == UI_FAN_STOP) {
		return 0;
	}

	int eff =
	    (int)((g_ui.pm_before - g_ui.pm_after) * 100.0f / g_ui.pm_before);
	if (eff < 0)
		eff = 0;
	if (eff > 99)
		eff = 99;
	return eff;
}

int ui_filter_min_pct(void) {
	int min = 100;
	for (int i = 0; i < UI_FILTER_COUNT; i++) {
		if (g_ui.filter_pct[i] < min) {
			min = g_ui.filter_pct[i];
		}
	}
	return min;
}

void ui_filter_reset(int index) {
	if (index < 0 || index >= UI_FILTER_COUNT) {
		return;
	}
	g_ui.filter_pct[index] = 100;
}

static void history_push(float before, float after) {
	g_ui.hist_before[g_ui.hist_pos] = before;
	g_ui.hist_after[g_ui.hist_pos] = after;
	g_ui.hist_pos = (uint8_t)((g_ui.hist_pos + 1) % UI_HISTORY_LEN);
	if (g_ui.hist_len < UI_HISTORY_LEN) {
		g_ui.hist_len++;
	}
}

void ui_state_tick(void) {
	if (!g_ui.powered) {
		return;
	}

	g_ui.session_sec++;

	int level = ui_fan_effective();
	if (level != UI_FAN_STOP) {
		g_ui.total_sec++;
	}

	history_push(g_ui.pm_before, g_ui.pm_after);
}

float ui_voc_value(float ppm) { return g_ui.voc_unit == 0 ? ppm : ppm * 2.5f; }

const char *ui_voc_unit_name(void) {
	return g_ui.voc_unit == 0 ? "ppm" : "mg/m3";
}

void ui_filter_days(int index, char *buf, int size) {
	int pct = 0;
	if (index >= 0 && index < UI_FILTER_COUNT) {
		pct = g_ui.filter_pct[index];
	}
	int days = pct * 30 / 100;
	snprintf(buf, size, "%d天", days);
}

void ui_runtime_str(char *buf, int size) {
	uint32_t sec = g_ui.session_sec;
	uint32_t minutes = sec / 60;
	uint32_t seconds = sec % 60;
	snprintf(buf, size, "%02u:%02u", (unsigned)minutes, (unsigned)seconds);
}

void ui_total_str(char *buf, int size) {
	snprintf(buf, size, "%uh", (unsigned)(g_ui.total_sec / 3600u));
}
