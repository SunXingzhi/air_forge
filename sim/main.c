/**
 * @file main.c
 * AirForge LVGL 桌面仿真入口（Windows / SDL2）
 *
 * 鼠标左键 = 触摸；滚轮 = 列表滚动。
 * 键盘模拟物理控件：F = 功能键（风量循环），P = 电源键（短按息屏/唤醒，长按 3s
 * 关机确认）。
 *
 * 传感器数据桥接（Windows）：默认尝试打开 COM5，读取 ESP32 串口输出的
 * "SENSOR: PM ok/invalid ... | VOC ok/invalid ..." 日志并写入 ui_state。
 * 可用命令行参数或环境变量 AIRFORGE_SIM_PORT 指定其它串口。
 */

#include <SDL2/SDL.h>

#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
#endif

#include "lvgl.h"
#include "ui.h"
#include "ui_state.h"

#define SIM_HOR_RES 240
#define SIM_VER_RES 280

/* 整数倍放大，配合 DPI aware 与最近邻缩放保证像素是方块 */
#define SIM_ZOOM 2.0f

#ifdef _WIN32
#define SIM_SERIAL_STALE_MS 12000u

static HANDLE s_com = INVALID_HANDLE_VALUE;
static char s_port[32];
static char s_line[512];
static size_t s_line_len;
static uint32_t s_last_rx_ms;
static uint32_t s_last_open_try_ms;
static FILE *s_trace;

static void sim_trace(const char *fmt, ...) {
	if (s_trace == NULL) {
		return;
	}
	va_list ap;
	va_start(ap, fmt);
	vfprintf(s_trace, fmt, ap);
	va_end(ap);
	fputc('\n', s_trace);
	fflush(s_trace);
}

static void sim_handle_line(const char *line) {
	const char *p = strstr(line, "SENSOR: ");
	if (p == NULL) {
		return;
	}

	bool pm_valid = strstr(p, "PM ok") != NULL;
	bool voc_valid = strstr(p, "VOC ok") != NULL;
	float pm = 0.0f;
	float voc = 0.0f;

	if (pm_valid) {
		const char *q = strstr(p, "PM ok");
		pm = strtof(q + 5, NULL);
	}
	if (voc_valid) {
		const char *q = strstr(p, "VOC ok");
		voc = strtof(q + 6, NULL);
	}
	ui_state_set_sensor(pm_valid, pm, voc_valid, voc);
	sim_trace("raw=[%s] pm_valid=%d pm=%.1f voc_valid=%d voc=%.1f",
		  p, pm_valid, pm, voc_valid, voc);
}

static bool sim_serial_try_open(void) {
	char path[40];
	snprintf(path, sizeof(path), "\\\\.\\%s", s_port);

	HANDLE h = CreateFileA(path, GENERIC_READ, 0, NULL, OPEN_EXISTING,
			       FILE_ATTRIBUTE_NORMAL, NULL);
	if (h == INVALID_HANDLE_VALUE) {
		return false;
	}

	DCB dcb;
	memset(&dcb, 0, sizeof(dcb));
	dcb.DCBlength = sizeof(dcb);
	if (!GetCommState(h, &dcb)) {
		CloseHandle(h);
		return false;
	}
	dcb.BaudRate = CBR_115200;
	dcb.ByteSize = 8;
	dcb.Parity = NOPARITY;
	dcb.StopBits = ONESTOPBIT;
	dcb.fBinary = TRUE;
	dcb.fParity = FALSE;
	dcb.fOutxCtsFlow = FALSE;
	dcb.fOutxDsrFlow = FALSE;
	dcb.fDtrControl = DTR_CONTROL_DISABLE;
	dcb.fDsrSensitivity = FALSE;
	dcb.fOutX = FALSE;
	dcb.fInX = FALSE;
	dcb.fRtsControl = RTS_CONTROL_DISABLE;
	dcb.fAbortOnError = FALSE;
	if (!SetCommState(h, &dcb)) {
		CloseHandle(h);
		return false;
	}

	COMMTIMEOUTS to;
	memset(&to, 0, sizeof(to));
	to.ReadIntervalTimeout = MAXDWORD;
	to.ReadTotalTimeoutMultiplier = 0;
	to.ReadTotalTimeoutConstant = 0;
	SetCommTimeouts(h, &to);
	PurgeComm(h, PURGE_RXCLEAR | PURGE_TXCLEAR);

	s_com = h;
	s_line_len = 0;
	sim_trace("opened %s", path);
	SDL_Log("serial bridge listening on %s", s_port);
	return true;
}

static void sim_serial_open(const char *port) {
	snprintf(s_port, sizeof(s_port), "%s", port);
	s_last_open_try_ms = SDL_GetTicks();
	const char *trace_path = getenv("AIRFORGE_SIM_TRACE");
	if (trace_path != NULL && trace_path[0] != '\0') {
		s_trace = fopen(trace_path, "a");
	}
	if (!sim_serial_try_open()) {
		sim_trace("open %s failed", s_port);
		SDL_Log("serial %s unavailable, retrying; UI stays at 0",
			s_port);
	}
}

static void sim_serial_poll(void) {
	uint32_t now = SDL_GetTicks();

	if (s_com == INVALID_HANDLE_VALUE) {
		if (now - s_last_open_try_ms >= 2000u) {
			s_last_open_try_ms = now;
			sim_serial_try_open();
		}
	} else {
		char buf[256];
		DWORD n = 0;
		while (true) {
			DWORD read = 0;
			if (!ReadFile(s_com, buf, sizeof(buf), &read, NULL)) {
				/* 设备拔出/重新枚举：释放句柄，稍后自动重连 */
				sim_trace("read failed err=%lu",
					  (unsigned long)GetLastError());
				CloseHandle(s_com);
				s_com = INVALID_HANDLE_VALUE;
				s_line_len = 0;
				break;
			}
			if (read == 0) {
				break;
			}
			for (DWORD i = 0; i < read; ++i) {
				char c = buf[i];
				if (c == '\r') {
					continue;
				}
				if (c == '\n') {
					s_line[s_line_len] = '\0';
					sim_handle_line(s_line);
					s_line_len = 0;
				} else if (s_line_len + 1 <
					   sizeof(s_line)) {
					s_line[s_line_len++] = c;
				}
			}
			s_last_rx_ms = now;
		}
	}

	if (s_last_rx_ms != 0 && now - s_last_rx_ms > SIM_SERIAL_STALE_MS) {
		s_last_rx_ms = 0;
		ui_state_set_sensor(false, 0.0f, false, 0.0f);
	}
}
#else
static void sim_serial_open(const char *port) { (void)port; }
static void sim_serial_poll(void) {}
#endif

int main(int argc, char **argv) {
#ifdef _WIN32
	SDL_SetHint(SDL_HINT_WINDOWS_DPI_AWARENESS, "permonitorv2");
#endif
	SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "0");

	lv_init();

	lv_display_t *disp = lv_sdl_window_create(SIM_HOR_RES, SIM_VER_RES);
	if (disp == NULL) {
		SDL_Log("failed to create SDL window");
		return 1;
	}
	lv_sdl_window_set_title(disp,
				"AirForge UI - 240x280  [F=Fan  P=Power]");
	lv_sdl_window_set_zoom(disp, SIM_ZOOM);

	lv_indev_t *mouse = lv_sdl_mouse_create();
	lv_indev_set_display(mouse, disp);

	lv_indev_t *keyboard = lv_sdl_keyboard_create();
	lv_indev_set_display(keyboard, disp);

	lv_indev_t *wheel = lv_sdl_mousewheel_create();
	lv_indev_set_display(wheel, disp);

	const char *port = argc > 1 ? argv[1] : getenv("AIRFORGE_SIM_PORT");
	if (port == NULL || port[0] == '\0') {
		port = "COM5";
	}
	sim_serial_open(port);

	ui_init();

	bool f_prev = false;
	bool p_prev = false;
	bool p_long = false;
	uint32_t p_down_ms = 0;

	while (1) {
		const Uint8 *keys = SDL_GetKeyboardState(NULL);

		bool f_now = keys[SDL_SCANCODE_F] != 0;
		if (f_now && !f_prev) {
			ui_key_fn();
		}
		f_prev = f_now;

		bool p_now = keys[SDL_SCANCODE_P] != 0;
		if (p_now && !p_prev) {
			p_down_ms = SDL_GetTicks();
			p_long = false;
		}
		if (p_now && !p_long && (SDL_GetTicks() - p_down_ms) >= 3000u) {
			p_long = true;
			ui_key_power_long();
		}
		if (!p_now && p_prev) {
			if (!p_long) {
				ui_key_power_short();
			}
		}
		p_prev = p_now;

		sim_serial_poll();

		uint32_t idle_ms = lv_timer_handler();
		if (idle_ms < 5) {
			idle_ms = 5;
		}
		if (idle_ms > 20) {
			idle_ms = 20;
		}
		SDL_Delay(idle_ms);
	}

	return 0;
}
