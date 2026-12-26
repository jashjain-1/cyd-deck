#include "calibration.h"
#include <math.h>
#include <string.h>
#include <stddef.h>

#if defined(ESP_PLATFORM) || defined(ARDUINO)
#include <Arduino.h>
#include <Preferences.h>
#endif

// 5-point reference targets for 480x320 landscape (matched to HUD)
const TouchPoint kCalTargets[TOUCH_CAL_POINTS] = {
    { 40,  40, true},
    {440,  40, true},
    {240, 160, true},
    { 40, 280, true},
    {440, 280, true}
};

static uint32_t crc32_ieee(const uint8_t *data, size_t len) {
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < len; i++) {
        crc ^= data[i];
        for (int b = 0; b < 8; b++) {
            crc = (crc & 1u) ? ((crc >> 1) ^ 0xEDB88320u) : (crc >> 1);
        }
    }
    return ~crc;
}

static bool solve3x3(double A[3][3], const double b[3], double x[3]) {
    double M[3][4];
    for (int r = 0; r < 3; r++) {
        M[r][0] = A[r][0]; M[r][1] = A[r][1]; M[r][2] = A[r][2]; M[r][3] = b[r];
    }
    for (int i = 0; i < 3; i++) {
        int piv = i;
        double mx = fabs(M[i][i]);
        for (int r = i + 1; r < 3; r++) {
            double v = fabs(M[r][i]);
            if (v > mx) { mx = v; piv = r; }
        }
        if (mx < 1e-9) return false;
        if (piv != i) {
            for (int c = 0; c < 4; c++) { double t = M[i][c]; M[i][c] = M[piv][c]; M[piv][c] = t; }
        }
        double d = M[i][i];
        for (int c = i; c < 4; c++) M[i][c] /= d;
        for (int r = 0; r < 3; r++) {
            if (r == i) continue;
            double f = M[r][i];
            for (int c = i; c < 4; c++) M[r][c] -= f * M[i][c];
        }
    }
    x[0] = M[0][3]; x[1] = M[1][3]; x[2] = M[2][3];
    return true;
}

bool touch_cal_solve(const TouchRaw raw[TOUCH_CAL_POINTS],
                     const TouchPoint scr[TOUCH_CAL_POINTS],
                     TouchCalBlob *out) {
    if (!raw || !scr || !out) return false;
    double A[3][3] = {{0}};
    double bx[3] = {0}, by[3] = {0};
    for (int i = 0; i < TOUCH_CAL_POINTS; i++) {
        double v[3] = {(double)raw[i].x, (double)raw[i].y, 1.0};
        for (int r = 0; r < 3; r++) {
            for (int c = 0; c < 3; c++) A[r][c] += v[r] * v[c];
            bx[r] += v[r] * (double)scr[i].x;
            by[r] += v[r] * (double)scr[i].y;
        }
    }
    double cx[3] = {0}, cy[3] = {0};
    if (!solve3x3(A, bx, cx) || !solve3x3(A, by, cy)) return false;

    double sum = 0.0, mx = 0.0;
    for (int i = 0; i < TOUCH_CAL_POINTS; i++) {
        double px = cx[0] * raw[i].x + cx[1] * raw[i].y + cx[2];
        double py = cy[0] * raw[i].x + cy[1] * raw[i].y + cy[2];
        double dx = px - scr[i].x, dy = py - scr[i].y;
        double e = sqrt(dx * dx + dy * dy);
        sum += e;
        if (e > mx) mx = e;
    }
    double mean = sum / (double)TOUCH_CAL_POINTS;
    if (mean > TOUCH_CAL_MAX_MEAN_PX || mx > TOUCH_CAL_MAX_PEAK_PX) return false;

    memset(out, 0, sizeof(*out));
    out->magic = TOUCH_CAL_MAGIC;
    out->version = TOUCH_CAL_VERSION;
    out->flags = 1;
    out->alpha_x = (float)cx[0]; out->beta_x = (float)cx[1]; out->delta_x = (float)cx[2];
    out->alpha_y = (float)cy[0]; out->beta_y = (float)cy[1]; out->delta_y = (float)cy[2];
    out->residual_mean_px = (float)mean;
    out->residual_max_px = (float)mx;
#if defined(ESP_PLATFORM) || defined(ARDUINO)
    out->calibrated_at_s = millis() / 1000u;
#endif
    out->crc32 = crc32_ieee((const uint8_t *)out, offsetof(TouchCalBlob, crc32));
    return true;
}

bool touch_cal_valid(const TouchCalBlob *b) {
    if (!b) return false;
    if (b->magic != TOUCH_CAL_MAGIC || b->version != TOUCH_CAL_VERSION || b->flags != 1u) return false;
    if (!isfinite(b->alpha_x) || !isfinite(b->beta_x) || !isfinite(b->delta_x) ||
        !isfinite(b->alpha_y) || !isfinite(b->beta_y) || !isfinite(b->delta_y) ||
        !isfinite(b->residual_mean_px) || !isfinite(b->residual_max_px)) return false;
    if (b->residual_mean_px < 0.0f || b->residual_max_px < 0.0f) return false;
    if (b->residual_mean_px > TOUCH_CAL_MAX_MEAN_PX || b->residual_max_px > TOUCH_CAL_MAX_PEAK_PX) return false;
    uint32_t expected = crc32_ieee((const uint8_t *)b, offsetof(TouchCalBlob, crc32));
    return expected == b->crc32;
}

TouchPoint touch_cal_apply(const TouchCalBlob *b, int16_t rx, int16_t ry) {
    TouchPoint p{0, 0, false};
    if (!b) return p;
    float fx = b->alpha_x * rx + b->beta_x * ry + b->delta_x;
    float fy = b->alpha_y * rx + b->beta_y * ry + b->delta_y;
    if (!isfinite(fx) || !isfinite(fy)) return p;
    if (fx < 0.0f) fx = 0.0f;
    if (fx > (float)(DISPLAY_W - 1)) fx = (float)(DISPLAY_W - 1);
    if (fy < 0.0f) fy = 0.0f;
    if (fy > (float)(DISPLAY_H - 1)) fy = (float)(DISPLAY_H - 1);
    p.x = (int16_t)lroundf(fx); p.y = (int16_t)lroundf(fy); p.pressed = true;
    return p;
}

bool touch_cal_load_nvs(TouchCalBlob *out) {
#if defined(ESP_PLATFORM) || defined(ARDUINO)
    if (!out) return false;
    Preferences p;
    if (!p.begin("cyd_touch", true)) return false;
    size_t len = p.getBytesLength("cal");
    if (len != sizeof(TouchCalBlob)) { p.end(); return false; }
    size_t got = p.getBytes("cal", out, sizeof(TouchCalBlob));
    p.end();
    return (got == sizeof(TouchCalBlob)) && touch_cal_valid(out);
#else
    (void)out;
    return false;
#endif
}

bool touch_cal_save_nvs(const TouchCalBlob *blob) {
#if defined(ESP_PLATFORM) || defined(ARDUINO)
    if (!blob || !touch_cal_valid(blob)) return false;
    Preferences p;
    if (!p.begin("cyd_touch", false)) return false;
    size_t w = p.putBytes("cal", blob, sizeof(TouchCalBlob));
    p.end();
    return w == sizeof(TouchCalBlob);
#else
    (void)blob;
    return false;
#endif
}

void touch_cal_erase_nvs(void) {
#if defined(ESP_PLATFORM) || defined(ARDUINO)
    Preferences p;
    if (p.begin("cyd_touch", false)) {
        p.remove("cal");
        p.end();
    }
#endif
}
