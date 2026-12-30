#pragma once

#include "driver/spi_master.h"
#include "driver/i2c_master.h"

/*
 * P169H002-CTP + 14 pin FPC 转接板，接到 ESP32-S3-DevKitC-1。
 *
 * 引脚选择避开了：GPIO0/3/45/46（strapping）、GPIO19/20（USB）、
 * GPIO26~37（Flash/Octal PSRAM）、GPIO43/44（UART0）。
 * 与转接板丝印的对应关系见 Doc/ESP32-IDF开发文档-v1.0.md §6.2.1。
 */

/* ---------- LCD：4 线 SPI，只有一根双向 SDA（DSA） ---------- */
#define BSP_LCD_SPI_HOST        SPI2_HOST
#define BSP_LCD_PIN_SCLK        12
#define BSP_LCD_PIN_MOSI        11
#define BSP_LCD_PIN_CS          13
#define BSP_LCD_PIN_DC          14
#define BSP_LCD_PIN_RST         15
#define BSP_LCD_PIN_BL          16
/* 厂商例程 LCD_BLK_Set() 为高电平开背光；若实测 PWR 低有效，把 ON/OFF 对调 */
#define BSP_LCD_BL_ON_LEVEL     1
#define BSP_LCD_BL_OFF_LEVEL    0

#define BSP_LCD_H_RES           240
#define BSP_LCD_V_RES           280
#define BSP_LCD_Y_OFFSET        20      /* 厂商例程：竖屏写 GRAM 时 y+20 */
#define BSP_LCD_SPI_CLOCK_HZ    SPI_MASTER_FREQ_10M

/* ---------- Touch：CST816T，I2C ---------- */
#define BSP_TOUCH_I2C_PORT      I2C_NUM_0
#define BSP_TOUCH_PIN_SDA       8
#define BSP_TOUCH_PIN_SCL       9
#define BSP_TOUCH_PIN_INT       10
#define BSP_TOUCH_PIN_RST       18
#define BSP_TOUCH_I2C_ADDR      0x15
#define BSP_TOUCH_I2C_HZ        100000  /* 首次点亮用 100 kHz；稳定后可改 400 kHz */
#define BSP_TOUCH_Y_OFFSET      5       /* 厂商例程：触摸 y+5 */

/*
 * ---------- 模拟传感器：GP2Y1014AU0F（PM2.5）+ MS1100（VOC） ----------
 *
 * 两个传感器均为 5 V 器件，禁止接 3.3 V 轨。5 V 取自 DevKitC-1 的 5V 引脚
 * （USB VBUS）；若改用外部电源，必须与主控共地。总电流约 150 mA
 * （MS1100 加热 80 mA + GP2Y 20 mA + LED 脉冲 20 mA），USB 供电足够。
 *
 * 两者输出都可能超过 ESP32-S3 ADC 的 3.3 V 上限，原理图已做分压：
 *   - GP2Y Vo：R24=10 kΩ + R22=22 kΩ，分压比 (10+22)/22 ≈ 1.4545，
 *     分压点并 C9=100 nF、经 R11=1 kΩ 进 ADC；τ≈(10k||22k)×100nF≈0.69 ms，
 *     因此 0.28 ms 规格采样点尚未建立，驱动固定等待 3 ms 后采样（见 gp2y1014.c）。
 *   - MS1100 AO：R10=10 kΩ + R4=16 kΩ，分压比 (10+16)/16 = 1.625，并 C6=100 nF。
 *
 * GP2Y1014AU0F（6 pin）接线（据原理图 U8）：
 *   1 V-LED   → 5 V 经 R15=100 Ω + R16=47 Ω（共 147 Ω，≈ 规格书 150 Ω）；并 C17=220 µF
 *   2 LED-GND → GND
 *   3 LED     → 直连 GPIO7；pin3 是 5 V 参考的开漏控制输入（内部上拉到 V-LED），
 *               GPIO7 推挽高电平只有 3.3 V，实测无法完全关断 LED（LED 持续点亮）；
 *               悬空时 pin3 会被拉到 ≥3.3 V，超出 ESP32 引脚耐压，不能用开漏关断。
 *               若要严格按规格书脉冲驱动，需硬件加 NPN 三极管做 5 V 侧开关。
 *   4 S-GND   → GND
 *   5 Vo      → R24=10K / R22=22K 分压 → R11=1K → GPIO5（ADC1_CH4）
 *   6 Vcc     → 5 V，C17=220 µF
 *
 * MS1100 模块（4 pin，KQ-2801 传感器 + 比较器）接线：
 *   VCC → 5 V；GND → GND；AO → 分压（R10=10K / R4=16K）→ GPIO4（ADC1_CH3）；DO → GPIO8
 *
 * 采样约束：GP2Y 规格书要求 LED 10 ms 周期脉冲、0.32 ms 脉宽、点亮后 0.28 ms 采样；
 * 本板 Vo 经 R24/R22/C9 低通（τ≈0.69 ms），0.28 ms 时未建立，驱动采用 10 ms 周期、
 * 3 ms 点灯后采样。ADC1 与 Wi-Fi 共用，必须使用 ADC1（ADC2 与 Wi-Fi 冲突）。
 */

/* ADC1 通道号：CH0=GPIO1，CH1=GPIO2，CH2=GPIO3……不可任意重映射 */
#define BSP_MS1100_ADC_CHANNEL   3      /* GPIO4 = ADC1_CH3（原理图 R10=10K / R4=16K 分压） */
#define BSP_MS1100_ADC_GPIO      4
#define BSP_MS1100_DIVIDER_RATIO (26.0f / 16.0f)

#define BSP_PM_ADC_CHANNEL       4      /* GPIO5 = ADC1_CH4（原理图 R24=10K / R22=22K 分压） */
#define BSP_PM_ADC_GPIO          5
#define BSP_PM_DIVIDER_RATIO     (32.0f / 22.0f)

/*
 * 本板标定：灵敏度采用 Sharp GP2Y1014AU0F 规格书（ED-15G001A）典型值
 *   K = 0.5 V per 100 µg/m³（范围 0.425~0.575 V），零点按本板实测取 500 mV
 *   （规格书 Voc 范围 0.1~1.1 V，典型 0.6 V；本机洁净空气实测约 540 mV）。
 *   换算：µg/m³ = (Vout_mV − 500) × 100 / 500
 */
#define BSP_PM_CALIB_ZERO_MV        500.0f
#define BSP_PM_CALIB_K_MV_PER_100UG 500.0f

#define BSP_PM_LED_GPIO          7      /* 原理图 U8 第 3 脚 LED → GPIO7 */
#define BSP_PM_LED_ON_LEVEL      0      /* GP2Y1014AU 规格书/参考代码：LED 引脚低电平点亮 */
#define BSP_PM_LED_OFF_LEVEL     1

/*
 * ---------- 人机控件：4 个独立按键 + 1 个 EC11 旋转编码器 ----------
 * 4 个按键（SW3~SW6）与 EC11 按压开关的另一端均接 GND，使用内部上拉，按下为低电平；
 * EC11 的 A/B 相也直接接 GND，需启用内部上拉（原理图无外部上拉）。
 *
 *   SW3 → GPIO47   SW4 → GPIO21   SW5 → GPIO17   SW6 → GPIO48
 *   EC11 A → GPIO39   B → GPIO40   按压 → GPIO41
 */
#define BSP_BTN_SW3_GPIO         47
#define BSP_BTN_SW4_GPIO         21
#define BSP_BTN_SW5_GPIO         17
#define BSP_BTN_SW6_GPIO         48
#define BSP_BTN_ACTIVE_LEVEL     0      /* 低电平有效 */

#define BSP_EC11_A_GPIO          39
#define BSP_EC11_B_GPIO          40
#define BSP_EC11_SW_GPIO         41
