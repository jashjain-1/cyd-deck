#include "touch_hal.h"
#include "cyd_config.h"
#include "app_state.h"

#if defined(ESP_PLATFORM) || defined(ARDUINO)
#include <Arduino.h>
#include <SPI.h>
#include <TFT_eSPI.h>
#include <esp_task_wdt.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <math.h>

static TouchCalBlob s_cal{};
static volatile bool s_calibrated = false;
static volatile bool s_cal_mode = false;
static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
static TouchRaw s_raw{0, 0, 0};
static volatile bool s_raw_down = false;
static volatile uint32_t s_hz = 0;

static inline int16_t median3(int16_t a, int16_t b, int16_t c) {
    if (a > b) { if (b > c) return b; return (a > c) ? c : a; }
    if (a > c) return a;
    return (b > c) ? c : b;
}

static void arm_penirq(SPIClass &bus) {
    digitalWrite(PIN_LCD_CS, HIGH);
    bus.beginTransaction(SPISettings(PIN_TOUCH_SPI_HZ, MSBFIRST, SPI_MODE0));
    digitalWrite(PIN_TOUCH_CS, LOW);
    bus.transfer(0xD0); // PD1=0, PD0=0: power down ADC, re-enable PENIRQ
    bus.transfer16(0x00);
    digitalWrite(PIN_TOUCH_CS, HIGH);
    bus.endTransaction();
}

// Match HUD's exact XPT2046 read sequence (keep ADC ref awake across 3-sample burst)
static int16_t xpt_read(SPIClass &bus, uint8_t cmd) {
    digitalWrite(PIN_LCD_CS, HIGH);
    bus.beginTransaction(SPISettings(PIN_TOUCH_SPI_HZ, MSBFIRST, SPI_MODE0));
    digitalWrite(PIN_TOUCH_CS, LOW);
    bus.transfer(cmd);
    int16_t v = (int16_t)((bus.transfer16(0x00) >> 3) & 0x0FFF);
    digitalWrite(PIN_TOUCH_CS, HIGH);
    bus.endTransaction();
    return v;
}

enum XptSample : int8_t { XPT_BUSY = -1, XPT_UP = 0, XPT_DOWN = 1 };

static XptSample sample_xpt(int16_t *ox, int16_t *oy, int16_t *oz) {
    if (!g_spi_bus_mutex || xSemaphoreTake(g_spi_bus_mutex, pdMS_TO_TICKS(12)) != pdTRUE) {
        return XPT_BUSY; // Bus held by UI render — do NOT fake a finger lift!
    }
    SPIClass &bus = TFT_eSPI::getSPIinstance();
    bool irq_low = (digitalRead(PIN_TOUCH_IRQ) == LOW);
    int16_t z1_probe = xpt_read(bus, 0xB1);
    if (!irq_low && z1_probe < 24) {
        arm_penirq(bus);
        xSemaphoreGive(g_spi_bus_mutex);
        *oz = z1_probe;
        return XPT_UP;
    }
    // Exact HUD burst commands: 0x91 (X), 0xD1 (Y), 0xB1 (Z1), 0xC1 (Z2)
    int16_t xs[3], ys[3], zs[3];
    for (int i = 0; i < 3; i++) {
        xs[i] = xpt_read(bus, 0x91);
        ys[i] = xpt_read(bus, 0xD1);
        zs[i] = xpt_read(bus, 0xB1);
        (void)xpt_read(bus, 0xC1);
    }
    arm_penirq(bus);
    xSemaphoreGive(g_spi_bus_mutex);

    int16_t rx = median3(xs[0], xs[1], xs[2]);
    int16_t ry = median3(ys[0], ys[1], ys[2]);
    int16_t z1 = median3(zs[0], zs[1], zs[2]);

    // Lighter resistive finger contact acceptance (z1 >= 2, coords inside [40..4080])
    if (rx < 40 || rx > 4080 || ry < 40 || ry > 4080 || z1 < 2) {
        *oz = z1;
        return XPT_UP;
    }
    *ox = rx; *oy = ry; *oz = z1;
    return XPT_DOWN;
}

// Fallback rough mapping for THIS physical ESP32-3248S035R (verified by HUD 8-pt verifier):
// raw X (0x91) is INVERTED (3475->40, 305->440), raw Y (0xD1) is POSITIVE (880->40, 3660->280).
static TouchPoint rough_map(int16_t rx, int16_t ry) {
    int x = (int)lroundf(-0.1262f * (float)rx + 478.5f);
    int y = (int)lroundf( 0.0863f * (float)ry -  36.0f);
    if (x < 0) x = 0;
    if (x >= DISPLAY_W) x = DISPLAY_W - 1;
    if (y < 0) y = 0;
    if (y >= DISPLAY_H) y = DISPLAY_H - 1;
    return TouchPoint{(int16_t)x, (int16_t)y, true};
}

static void touch_task_fn(void *param) {
    (void)param;
    esp_task_wdt_add(nullptr);
    TickType_t last_wake = xTaskGetTickCount();
    const TickType_t period = pdMS_TO_TICKS(TOUCH_SAMPLE_PERIOD_MS);
    uint8_t press_cnt = 0, rel_cnt = 0;
    bool down = false;
    int16_t last_x = 0, last_y = 0;
    int16_t prev_x = 0, prev_y = 0;
    float fx = 0.0f, fy = 0.0f;
    uint32_t cnt = 0;
    uint32_t hz_t0 = millis();

    while (true) {
        esp_task_wdt_reset();
        g_touch_heartbeat_ms = millis();
        int16_t rx = 0, ry = 0, rz = 0;
        XptSample smp = sample_xpt(&rx, &ry, &rz);
        if (smp == XPT_BUSY) {
            vTaskDelayUntil(&last_wake, period);
            continue; // Preserve debounce/drag state while UI owns HSPI
        }
        bool raw_hit = (smp == XPT_DOWN);
        cnt++;
        uint32_t now = millis();
        if (now - hz_t0 >= 1000u) { s_hz = cnt; cnt = 0; hz_t0 = now; }

        portENTER_CRITICAL(&s_mux);
        s_raw_down = raw_hit;
        if (raw_hit) { s_raw.x = rx; s_raw.y = ry; s_raw.z = rz; }
        portEXIT_CRITICAL(&s_mux);

        if (raw_hit) {
            rel_cnt = 0;
            if (press_cnt < 10) press_cnt++;
            if (press_cnt >= 2) {
                TouchPoint pt = s_calibrated ? touch_cal_apply(&s_cal, rx, ry) : rough_map(rx, ry);
                if (!s_cal_mode && g_touch_queue) {
                    if (!down) {
                        down = true;
                        fx = (float)pt.x; fy = (float)pt.y;
                        last_x = prev_x = pt.x; last_y = prev_y = pt.y;
                        TouchEvent ev{TEVT_DOWN, pt.x, pt.y};
                        xQueueSend(g_touch_queue, &ev, 0);
                    } else {
                        // Light EMA smoothing eliminates XPT2046 jitter during finger swipes
                        fx = fx * 0.45f + (float)pt.x * 0.55f;
                        fy = fy * 0.45f + (float)pt.y * 0.55f;
                        int16_t sx = (int16_t)(fx + 0.5f);
                        int16_t sy = (int16_t)(fy + 0.5f);
                        if (abs(sx - last_x) >= 4 || abs(sy - last_y) >= 4) {
                            prev_x = last_x; prev_y = last_y;
                            last_x = sx; last_y = sy;
                            TouchEvent ev{TEVT_MOVE, sx, sy};
                            xQueueSend(g_touch_queue, &ev, 0);
                        }
                    }
                }
            }
        } else {
            press_cnt = 0;
            if (rel_cnt < 10) rel_cnt++;
            // Hold 40 ms release debounce so mid-swipe skips don't split swipes into dead taps
            if (down && rel_cnt >= 4) {
                down = false;
                if (!s_cal_mode && g_touch_queue) {
                    // Use previous settled point to avoid noisy lift-off pressure spike
                    TouchEvent ev{TEVT_UP, prev_x, prev_y};
                    xQueueSend(g_touch_queue, &ev, 0);
                }
            }
        }
        vTaskDelayUntil(&last_wake, period);
    }
}

void touch_hal_init(void) {
    pinMode(PIN_TOUCH_CS, OUTPUT);
    digitalWrite(PIN_TOUCH_CS, HIGH);
    pinMode(PIN_TOUCH_IRQ, INPUT);
    s_calibrated = touch_cal_load_nvs(&s_cal);

    // Validate against HUD's verified 3.5" ST7796 panel signature:
    // raw X (0x91) -> SCREEN X with negative slope, raw Y (0xD1) -> SCREEN Y with positive slope.
    if (s_calibrated &&
        (s_cal.alpha_x > -0.06f || s_cal.alpha_x < -0.20f ||
         s_cal.beta_y < 0.04f || s_cal.beta_y > 0.15f ||
         fabsf(s_cal.beta_x) > 0.03f ||
         fabsf(s_cal.alpha_y) > 0.03f)) {
        touch_cal_erase_nvs();
        s_calibrated = false;
    }

    // Seed with HUD's exact verified 5-point matrix so touch works accurately out of the box
    if (!s_calibrated) {
        TouchRaw raw[TOUCH_CAL_POINTS] = {
            {3475,  880, 1000}, // Top-Left     (40,  40)
            { 305,  880, 1000}, // Top-Right    (440, 40)
            {1890, 2270, 1000}, // Center       (240,160)
            {3475, 3660, 1000}, // Bottom-Left  (40, 280)
            { 305, 3660, 1000}  // Bottom-Right (440,280)
        };
        if (touch_cal_solve(raw, kCalTargets, &s_cal)) {
            s_calibrated = true;
            touch_cal_save_nvs(&s_cal);
        }
    }
}

bool touch_hal_start_task(void) {
    BaseType_t ok = xTaskCreatePinnedToCore(
        touch_task_fn, "cyd_touch", TOUCH_TASK_STACK, nullptr,
        TOUCH_TASK_PRIO, nullptr, TOUCH_TASK_CORE);
    return ok == pdPASS;
}

bool touch_hal_is_calibrated(void) { return s_calibrated; }

bool touch_hal_set_calibration(const TouchCalBlob *blob) {
    if (!blob || !touch_cal_valid(blob)) return false;
    if (!touch_cal_save_nvs(blob)) return false;
    portENTER_CRITICAL(&s_mux);
    s_cal = *blob;
    s_calibrated = true;
    portEXIT_CRITICAL(&s_mux);
    return true;
}

void touch_hal_set_cal_mode(bool on) { s_cal_mode = on; }

bool touch_hal_get_raw(int16_t *rx, int16_t *ry, int16_t *rz) {
    portENTER_CRITICAL(&s_mux);
    bool d = s_raw_down;
    if (rx) *rx = s_raw.x;
    if (ry) *ry = s_raw.y;
    if (rz) *rz = s_raw.z;
    portEXIT_CRITICAL(&s_mux);
    return d;
}

uint32_t touch_hal_get_sample_hz(void) { return s_hz; }
#else
void touch_hal_init(void) {}
bool touch_hal_start_task(void) { return true; }
bool touch_hal_is_calibrated(void) { return true; }
bool touch_hal_set_calibration(const TouchCalBlob *) { return true; }
void touch_hal_set_cal_mode(bool) {}
bool touch_hal_get_raw(int16_t *, int16_t *, int16_t *) { return false; }
uint32_t touch_hal_get_sample_hz(void) { return 0; }
#endif
