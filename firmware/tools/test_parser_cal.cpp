// Host unit tests for http_parser.cpp and touch/calibration.cpp (no mocks)
// Build: g++ -std=gnu++17 -O2 -Wall -Wextra -Iinclude -Isrc tools/test_parser_cal.cpp src/net/http_parser.cpp src/touch/calibration.cpp -o previews/test_parser_cal.exe -lm
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <stddef.h>
#include "app_state.h"
#include "cyd_config.h"
#include "net/http_parser.h"
#include "touch/touch_hal.h"

static int g_fails = 0;
#define CHECK(cond, msg) do { if (!(cond)) { printf("FAIL: %s\n", msg); g_fails++; } } while (0)

static uint32_t crc32_local(const uint8_t *d, size_t n) {
    uint32_t c = 0xFFFFFFFFu;
    for (size_t i = 0; i < n; i++) {
        c ^= d[i];
        for (int b = 0; b < 8; b++) c = (c & 1u) ? ((c >> 1) ^ 0xEDB88320u) : (c >> 1);
    }
    return ~c;
}

int main() {
    // 1. Parser NaN/Inf/bounds tests
    AppState st{};
    char l1[] = "price\tNaN";
    char l2[] = "pct\tInf";
    char l3[] = "prev_pt\t999";
    char l4[] = "prev_pt\t-50";
    char l5[] = "ac\tAI101\t0\t0\t35000\t450\t90\tNaN\t180\tA320\t1234\t0\tBOM\tDEL\t0\t0\t250";
    parse_stock_line(st, l1);
    parse_stock_line(st, l2);
    parse_stock_line(st, l3);
    CHECK(isfinite(st.detail.price) && st.detail.price == 0.0f, "stock price NaN rejected");
    CHECK(isfinite(st.detail.pct) && st.detail.pct == 0.0f, "stock pct Inf rejected");
    CHECK(st.detail.prev_pt == 100, "prev_pt clamped high");
    parse_stock_line(st, l4);
    CHECK(st.detail.prev_pt == -1, "prev_pt clamped low");
    parse_radar_line(st, l5);
    CHECK(st.naircraft == 1 && isfinite(st.aircraft[0].dist), "radar dist NaN rejected");
    CHECK(st.aircraft[0].prog == 100, "radar prog clamped to 100");

    // 2. Touch calibration solver + NaN/flags/clamp validation
    TouchRaw raw[TOUCH_CAL_POINTS] = {
        {3475,  880, 1000},
        { 305,  880, 1000},
        {1890, 2270, 1000},
        {3475, 3660, 1000},
        { 305, 3660, 1000},
    };
    TouchCalBlob blob{};
    CHECK(touch_cal_solve(raw, kCalTargets, &blob), "valid 5-pt solve succeeds");
    CHECK(touch_cal_valid(&blob), "fresh blob passes validation");
    TouchPoint p0 = touch_cal_apply(&blob, 3475, 880);
    CHECK(p0.pressed && abs(p0.x - 40) <= 2 && abs(p0.y - 40) <= 2, "TL maps near (40,40)");

    // Collinear points must fail
    TouchRaw col[TOUCH_CAL_POINTS] = {{100,100,500},{200,200,500},{300,300,500},{400,400,500},{500,500,500}};
    TouchCalBlob bad{};
    CHECK(!touch_cal_solve(col, kCalTargets, &bad), "collinear raw points rejected");

    // NaN residual with valid CRC must fail
    TouchCalBlob nan_blob = blob;
    nan_blob.residual_mean_px = NAN;
    nan_blob.crc32 = crc32_local((const uint8_t *)&nan_blob, offsetof(TouchCalBlob, crc32));
    CHECK(!touch_cal_valid(&nan_blob), "NaN residual rejected even with valid CRC");

    // Negative residual with valid CRC must fail
    TouchCalBlob neg_blob = blob;
    neg_blob.residual_max_px = -1.0f;
    neg_blob.crc32 = crc32_local((const uint8_t *)&neg_blob, offsetof(TouchCalBlob, crc32));
    CHECK(!touch_cal_valid(&neg_blob), "negative residual rejected");

    // Bad flags with valid CRC must fail
    TouchCalBlob flg_blob = blob;
    flg_blob.flags = 0u;
    flg_blob.crc32 = crc32_local((const uint8_t *)&flg_blob, offsetof(TouchCalBlob, crc32));
    CHECK(!touch_cal_valid(&flg_blob), "bad flags rejected");

    // NaN coeff in apply returns pressed=false
    TouchCalBlob app_nan = blob;
    app_nan.alpha_x = NAN;
    CHECK(!touch_cal_apply(&app_nan, 1000, 1000).pressed, "apply rejects NaN coeff");

    // Out-of-bounds clamp
    TouchPoint p_hi = touch_cal_apply(&blob, -5000, 9999);
    CHECK(p_hi.pressed && p_hi.x == DISPLAY_W - 1 && p_hi.y == DISPLAY_H - 1, "apply clamps to display bounds");

    printf("TEST_PARSER_CAL DONE: fails=%d\n", g_fails);
    return g_fails ? 1 : 0;
}
