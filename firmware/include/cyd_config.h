#pragma once
#include <stdint.h>

// Board identity: Sunton CYD ESP32-3248S035R (matched to HUD/include/dashcue_config.h)
#define CYD_HW_REVISION "cyd-3248s035r-st7796"
#define CYD_FW_VERSION  "1.0.0"

// Shared HSPI bus: ST7796 480x320 LCD + XPT2046 resistive touch
#define PIN_LCD_MISO    12
#define PIN_LCD_MOSI    13
#define PIN_LCD_SCLK    14
#define PIN_LCD_CS      15
#define PIN_LCD_DC      2
#define PIN_LCD_RST     -1
#define PIN_LCD_BL      27
#define PIN_LCD_BL_ALT  21   // Legacy 2.8" CYD guard held HIGH if unused

#define PIN_TOUCH_CS    33
#define PIN_TOUCH_IRQ   36
#define PIN_TOUCH_SPI_HZ 2500000u

// Unused onboard peripherals kept safely silenced/off per user config
#define PIN_LED_R       4
#define PIN_LED_G       16
#define PIN_LED_B       17
#define PIN_SPEAKER     26   // Clamped LOW at boot to silence 8002A amp
#define PIN_BUTTON_BOOT 0    // Active LOW: 4s hold enters AP setup / recalibrate recovery

// Backlight LEDC PWM (5 kHz flicker-free, 8-bit)
#define BL_PWM_CHANNEL  0
#define BL_PWM_FREQ_HZ  5000
#define BL_PWM_BITS     8

// Logical display dimensions (landscape, setRotation(1), TFT_BGR, invertDisplay(false))
#define DISPLAY_W       480
#define DISPLAY_H       320

// FreeRTOS task topology (dual-core ESP32-WROOM-32, no PSRAM)
#define NET_TASK_CORE       0
#define NET_TASK_PRIO       3
#define NET_TASK_STACK      12288u

#define TOUCH_TASK_CORE     1
#define TOUCH_TASK_PRIO     5
#define TOUCH_TASK_STACK    3584u

#define UI_TASK_CORE        1
#define UI_TASK_PRIO        4
#define UI_TASK_STACK       10240u

// Reliability & watchdog budgets
#define WDT_TIMEOUT_S           20u
#define SUPERVISOR_STALL_MS     24000u  // > WDT_TIMEOUT_S so hardware TWDT dumps backtrace first
#define HEAP_PANIC_FLOOR_B      14336u
#define TOUCH_SAMPLE_PERIOD_MS  10u    // 100 Hz
#define UI_IDLE_TICK_MS         25u
#define HEAP_FLOOR_FREE_BYTES   24576u
#define HEAP_FLOOR_LARGEST_B    12288u
#define STANDBY_WAKE_HOLD_MS    30000u
#define BOOT_RECOVERY_HOLD_MS   4000u

// Viewer-aware polling intervals (ms)
#define POLL_PC_FAST_MS     900u
#define POLL_PC_SLOW_MS     4000u
#define POLL_STATE_MS       5000u
#define POLL_NOW_FAST_MS    900u
#define POLL_NOW_SLOW_MS    2500u
#define POLL_RADAR_MS       15000u
#define POLL_COMMS_MS       10000u
#define POLL_NEWS_MS        120000u
#define HTTP_TIMEOUT_MS     2800u
#define ART_SIZE            96
#define ART_BYTES           (ART_SIZE * ART_SIZE * 2) // 18432 B RGB565 LE
#define PIN_SRC_W           480
#define PIN_SRC_H           300
#define PIN_SRC_BYTES       ((PIN_SRC_W / 8) * PIN_SRC_H) // 18000 B 1-bpp

// Touch calibration NVS bounds (calibrated for 3.5" 480x320 resistive finger taps)
#define TOUCH_CAL_MAGIC         0x4443414Cu
#define TOUCH_CAL_VERSION       1u
#define TOUCH_CAL_POINTS        5
#define TOUCH_CAL_MAX_MEAN_PX   14.0f
#define TOUCH_CAL_MAX_PEAK_PX   24.0f

// AP Setup Portal
#define SETUP_AP_SSID       "CYD-Desk-Setup"
#define SETUP_AP_PASS       ""          // Open local setup AP

// USB-Serial Data Bridge (zero-Wi-Fi plug-and-play over CH340/CP210x cable)
#define USB_LINK_BAUD       460800u
#define USB_RX_BUF_SIZE     8192u
#define USB_USE_DEFAULT     1           // 1 = prefer USB-Serial when attached (Wi-Fi fallback)
