/**
 * @file lv_conf.h
 * LVGL 9.3 固件配置（AirForge / ESP32-S3）
 *
 * 目标面板：P169H002 240x280 竖屏 / RGB565；仅保留 UI 所需模块。
 */

#ifndef LV_CONF_H
#define LV_CONF_H

#define LV_COLOR_DEPTH 16

/* 内部 RAM 有限，按实际 UI 需求分配 LVGL 堆 */
#define LV_MEM_SIZE (64U * 1024U)

#define LV_DEF_REFR_PERIOD 16
#define LV_USE_OS LV_OS_NONE

/* 固件不使用 SDL，使用 P169H002 自定义显示/触摸 port */
#define LV_USE_SDL 0

#define LV_FONT_MONTSERRAT_14 1
#define LV_FONT_UNSCII_8 0
#define LV_FONT_UNSCII_16 0

#define LV_USE_SYSMON 0
#define LV_USE_PERF_MONITOR 0
#define LV_USE_MEM_MONITOR 0

#endif /* LV_CONF_H */
