#pragma once
#include <stdint.h>
#include <stdbool.h>
#include "cyd_config.h"

struct TouchPoint {
    int16_t x;
    int16_t y;
    bool pressed;
};

struct TouchRaw {
    int16_t x;
    int16_t y;
    int16_t z;
};

#pragma pack(push, 1)
struct TouchCalBlob {
    uint32_t magic;
    uint16_t version;
    uint16_t flags;
    float alpha_x, beta_x, delta_x;
    float alpha_y, beta_y, delta_y;
    float residual_mean_px;
    float residual_max_px;
    uint32_t calibrated_at_s;
    uint32_t crc32;
};
#pragma pack(pop)

extern const TouchPoint kCalTargets[TOUCH_CAL_POINTS];

bool touch_cal_solve(const TouchRaw raw[TOUCH_CAL_POINTS],
                     const TouchPoint scr[TOUCH_CAL_POINTS],
                     TouchCalBlob *out_blob);
bool touch_cal_valid(const TouchCalBlob *blob);
TouchPoint touch_cal_apply(const TouchCalBlob *blob, int16_t raw_x, int16_t raw_y);
bool touch_cal_load_nvs(TouchCalBlob *out_blob);
bool touch_cal_save_nvs(const TouchCalBlob *blob);
void touch_cal_erase_nvs(void);
