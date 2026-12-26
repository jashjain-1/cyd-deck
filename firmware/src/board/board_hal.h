#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#if defined(ESP_PLATFORM) || defined(ARDUINO)
#include <esp_system.h>
#endif

void board_init(void);
void board_set_backlight_pct(uint8_t pct);
uint8_t board_get_backlight_pct(void);
void board_set_rgb_led(uint8_t r, uint8_t g, uint8_t b); // 0..255 logical brightness (handles active-LOW PWM)
bool board_boot_button_pressed(void);
void board_reboot(void);

uint32_t board_get_free_heap(void);
uint32_t board_get_min_free_heap(void);
uint32_t board_get_largest_free_block(void);
const char *board_get_reset_reason_str(void);
uint32_t board_get_crash_count(void);
void board_mark_boot_healthy(void);
