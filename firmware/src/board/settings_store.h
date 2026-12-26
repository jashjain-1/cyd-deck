#pragma once
#include <stdint.h>
#include <stdbool.h>

struct DeviceSettings {
    char wifi_ssid[36];
    char wifi_pass[68];
    char hub_host[48];
    char hub_fallback[48];
    uint16_t hub_port;
    char hub_token[68];
    uint8_t clock_24h;
    uint8_t brightness;
};

void settings_load(DeviceSettings &out);
bool settings_save(const DeviceSettings &cfg);
