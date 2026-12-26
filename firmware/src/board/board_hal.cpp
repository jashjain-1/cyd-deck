#include "board_hal.h"
#include "cyd_config.h"
#include "app_state.h"

#if defined(ESP_PLATFORM) || defined(ARDUINO)
#include <Arduino.h>
#include <Preferences.h>
#include <esp_heap_caps.h>
#include <esp_system.h>

static uint8_t s_backlight_pct = 85;
static uint32_t s_crash_count = 0;

void board_init(void) {
    if (!g_spi_bus_mutex) g_spi_bus_mutex = xSemaphoreCreateMutex();
    if (!g_state_mutex)   g_state_mutex   = xSemaphoreCreateMutex();
    if (!g_art_mutex)     g_art_mutex     = xSemaphoreCreateMutex();

    // Silence onboard speaker amplifier (8002A) immediately at boot
    pinMode(PIN_SPEAKER, OUTPUT);
    digitalWrite(PIN_SPEAKER, LOW);

    // Onboard RGB LED (common anode, active LOW -> preload duty 255 OFF before attaching pin)
    ledcSetup(1, BL_PWM_FREQ_HZ, 8);
    ledcSetup(2, BL_PWM_FREQ_HZ, 8);
    ledcSetup(3, BL_PWM_FREQ_HZ, 8);
    ledcWrite(1, 255u);
    ledcWrite(2, 255u);
    ledcWrite(3, 255u);
    ledcAttachPin(PIN_LED_R, 1);
    ledcAttachPin(PIN_LED_G, 2);
    ledcAttachPin(PIN_LED_B, 3);

    // BOOT button (recovery hold only)
    pinMode(PIN_BUTTON_BOOT, INPUT_PULLUP);

    // Backlight pins driven HIGH immediately, then LEDC 5 kHz 8-bit PWM on GPIO 27
    pinMode(PIN_LCD_BL, OUTPUT);
    digitalWrite(PIN_LCD_BL, HIGH);
    pinMode(PIN_LCD_BL_ALT, OUTPUT);
    digitalWrite(PIN_LCD_BL_ALT, HIGH);

    ledcSetup(BL_PWM_CHANNEL, BL_PWM_FREQ_HZ, BL_PWM_BITS);
    ledcAttachPin(PIN_LCD_BL, BL_PWM_CHANNEL);
    board_set_backlight_pct(s_backlight_pct);

    // Track abnormal resets in NVS
    esp_reset_reason_t r = esp_reset_reason();
    bool bad = (r == ESP_RST_PANIC || r == ESP_RST_INT_WDT || r == ESP_RST_TASK_WDT || r == ESP_RST_WDT);
    Preferences p;
    if (p.begin("cyd_sys", false)) {
        s_crash_count = p.getUInt("crashes", 0);
        if (bad) {
            s_crash_count++;
            p.putUInt("crashes", s_crash_count);
        }
        p.end();
    }
}

void board_mark_boot_healthy(void) {
    if (s_crash_count == 0) return;
    Preferences p;
    if (p.begin("cyd_sys", false)) {
        p.putUInt("crashes", 0);
        p.end();
        s_crash_count = 0;
    }
}

uint32_t board_get_crash_count(void) {
    return s_crash_count;
}

void board_set_backlight_pct(uint8_t pct) {
    if (pct < 10) pct = 10;
    if (pct > 100) pct = 100;
    s_backlight_pct = pct;
    uint32_t duty = ((uint32_t)pct * 255u) / 100u;
    ledcWrite(BL_PWM_CHANNEL, duty);
}

uint8_t board_get_backlight_pct(void) {
    return s_backlight_pct;
}

void board_set_rgb_led(uint8_t r, uint8_t g, uint8_t b) {
    ledcWrite(1, 255u - r);
    ledcWrite(2, 255u - g);
    ledcWrite(3, 255u - b);
}

bool board_boot_button_pressed(void) {
    return digitalRead(PIN_BUTTON_BOOT) == LOW;
}

void board_reboot(void) {
    esp_restart();
}

uint32_t board_get_free_heap(void) {
    return (uint32_t)ESP.getFreeHeap();
}

uint32_t board_get_min_free_heap(void) {
    return (uint32_t)ESP.getMinFreeHeap();
}

uint32_t board_get_largest_free_block(void) {
    return (uint32_t)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT);
}

const char *board_get_reset_reason_str(void) {
    switch (esp_reset_reason()) {
        case ESP_RST_POWERON:   return "Power-On";
        case ESP_RST_EXT:       return "Ext Pin";
        case ESP_RST_SW:        return "SW Reset";
        case ESP_RST_PANIC:     return "Panic";
        case ESP_RST_INT_WDT:   return "Int WDT";
        case ESP_RST_TASK_WDT:  return "Task WDT";
        case ESP_RST_WDT:       return "WDT";
        case ESP_RST_DEEPSLEEP: return "Deep Sleep";
        case ESP_RST_BROWNOUT:  return "Brownout";
        default:                return "Unknown";
    }
}
#endif
