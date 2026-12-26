#pragma once
#include <stdint.h>
#include <stdbool.h>
#include "calibration.h"

void touch_hal_init(void);
bool touch_hal_start_task(void);
bool touch_hal_is_calibrated(void);
bool touch_hal_set_calibration(const TouchCalBlob *blob);
void touch_hal_set_cal_mode(bool on);
bool touch_hal_get_raw(int16_t *rx, int16_t *ry, int16_t *rz);
uint32_t touch_hal_get_sample_hz(void);
