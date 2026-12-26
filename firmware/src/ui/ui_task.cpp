#include "ui_task.h"
#include "ui_screens.h"
#include "glass_gfx.h"
#include "cyd_config.h"
#include "app_state.h"
#include "board/board_hal.h"
#include "board/settings_store.h"
#include "touch/touch_hal.h"
#include "net/net_task.h"

#if defined(ESP_PLATFORM) || defined(ARDUINO)
#include <Arduino.h>
#include <TFT_eSPI.h>
#include <esp_task_wdt.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

TFT_eSPI g_tft = TFT_eSPI();

static UiLocal s_loc{};
static AppState s_snap{};

static void on_brightness_cb(uint8_t pct) {
    board_set_backlight_pct(pct);
    DeviceSettings cfg;
    settings_load(cfg);
    cfg.brightness = pct;
    settings_save(cfg);
}

static void on_recal_cb(void) {
    s_loc.page = PAGE_CALIBRATE;
    s_loc.cal_step = 0;
    s_loc.cal_error = false;
    touch_hal_set_cal_mode(true);
}

static void on_portal_cb(void) {
    s_loc.page = PAGE_SETUP_PORTAL;
    net_trigger_portal();
}

static void on_reboot_cb(void) {
    board_reboot();
}

bool ui_init_display(void) {
    g_tft.init();
    g_tft.setRotation(1);          // Landscape 480x320 (matched to HUD)
    g_tft.setSwapBytes(false);     // Direct pushColors(..., true) swaps inside pushColors
    g_tft.invertDisplay(false);    // Confirmed on HUD: true inverts panel colors!
    g_tft.fillScreen(Col::BG_BASE);

    DeviceSettings cfg;
    settings_load(cfg);
    s_loc.brightness = cfg.brightness;
    board_set_backlight_pct(cfg.brightness);
    return true;
}

static void run_calibration_step(bool &dirty) {
    static TouchRaw pts[TOUCH_CAL_POINTS];
    static bool waiting_release = false;
    int16_t rx = 0, ry = 0, rz = 0;
    bool down = touch_hal_get_raw(&rx, &ry, &rz);
    if (waiting_release) {
        if (!down) waiting_release = false;
        return;
    }
    if (!down) return;

    // Discard unsettled first-contact sample (per HUD touch_hal.cpp)
    vTaskDelay(pdMS_TO_TICKS(45));
    int32_t sx = 0, sy = 0;
    int n = 0;
    for (int i = 0; i < 6; i++) {
        int16_t tx = 0, ty = 0, tz = 0;
        if (touch_hal_get_raw(&tx, &ty, &tz)) { sx += tx; sy += ty; n++; }
        vTaskDelay(pdMS_TO_TICKS(18));
    }
    if (n < 2) return; // Glitched tap, wait for firm contact

    pts[s_loc.cal_step].x = (int16_t)(sx / n);
    pts[s_loc.cal_step].y = (int16_t)(sy / n);
    pts[s_loc.cal_step].z = rz;
    waiting_release = true;
    s_loc.cal_step++;
    s_loc.cal_error = false;
    dirty = true;

    if (s_loc.cal_step >= TOUCH_CAL_POINTS) {
        TouchCalBlob blob;
        if (touch_cal_solve(pts, kCalTargets, &blob) && touch_hal_set_calibration(&blob)) {
            touch_hal_set_cal_mode(false);
            s_loc.page = PAGE_HOME;
            s_loc.cal_step = 0;
        } else {
            s_loc.cal_step = 0;
            s_loc.cal_error = true;
        }
    }
}

static void update_rgb_led(const AppState &st, const UiLocal &loc, uint32_t now) {
    static uint32_t s_last_art_seq = 0xFFFFFFFFu;
    static uint8_t s_art_r = 90, s_art_g = 120, s_art_b = 255;
    static uint8_t s_last_ncnt = 0;
    static uint32_t s_notif_flash_until = 0;

    if (st.notif_cnt > s_last_ncnt && now > 4000u) {
        s_notif_flash_until = now + 4500u;
    }
    s_last_ncnt = st.notif_cnt;

    // Sample dominant ambient color from album art once per song change
    if (g_album_art_ready && st.art_seq != s_last_art_seq) {
        if (!g_art_mutex || xSemaphoreTake(g_art_mutex, pdMS_TO_TICKS(10)) == pdTRUE) {
            s_last_art_seq = st.art_seq;
            uint32_t sr = 0, sg = 0, sb = 0, cnt = 0;
            for (int y = 8; y < ART_SIZE - 8; y += 8) {
                for (int x = 8; x < ART_SIZE - 8; x += 8) {
                    uint16_t p = g_album_art[y * ART_SIZE + x];
                    uint32_t r = ((p >> 11) & 0x1F) * 255u / 31u;
                    uint32_t g = ((p >> 5) & 0x3F) * 255u / 63u;
                    uint32_t b = (p & 0x1F) * 255u / 31u;
                    sr += r; sg += g; sb += b; cnt++;
                }
            }
            if (g_art_mutex) xSemaphoreGive(g_art_mutex);
            if (cnt > 0) {
                uint8_t ar = (uint8_t)(sr / cnt), ag = (uint8_t)(sg / cnt), ab = (uint8_t)(sb / cnt);
                uint8_t mx = ar > ag ? (ar > ab ? ar : ab) : (ag > ab ? ag : ab);
                if (mx < 32) { s_art_r = 96; s_art_g = 128; s_art_b = 255; }
                else {
                    s_art_r = (uint8_t)((uint32_t)ar * 255u / mx);
                    s_art_g = (uint8_t)((uint32_t)ag * 255u / mx);
                    s_art_b = (uint8_t)((uint32_t)ab * 255u / mx);
                }
            }
        }
    }

    // Triangle wave 0..255 helpers (integer-only, zero float cost)
    auto tri = [](uint32_t t, uint32_t period_ms) -> uint8_t {
        uint32_t p = t % period_ms;
        uint32_t half = period_ms / 2u;
        return (uint8_t)((p < half) ? (p * 255u / half) : ((period_ms - p) * 255u / half));
    };

    // Priority 1: Standby / PC locked -> completely dark
    if (loc.page == PAGE_STANDBY) { board_set_rgb_led(0, 0, 0); return; }

    // Priority 2: Incoming call -> alternating emerald / coral pulse
    if (st.call_active && (!loc.call_dismissed_local || strcmp(st.call_id, loc.dismissed_call_id) != 0)) {
        uint8_t w = tri(now, 650u);
        uint8_t amp = (uint8_t)(28 + (w * 72u) / 255u);
        if ((now / 650u) & 1u) board_set_rgb_led(amp, amp / 6u, amp / 6u);
        else board_set_rgb_led(amp / 8u, amp, amp / 3u);
        return;
    }

    // Priority 3: Focus timer finished -> calm emerald double-pulse
    if (st.timer_done_alert) {
        uint8_t w = tri(now, 900u);
        uint8_t g = (uint8_t)((w * 92u) / 255u);
        board_set_rgb_led(g / 6u, g, g / 3u);
        return;
    }

    // Priority 4: Fresh notification arrived -> 4.5s sky-blue fade pulse
    if ((int32_t)(now - s_notif_flash_until) < 0) {
        uint8_t w = tri(now, 1100u);
        uint8_t v = (uint8_t)(10 + (w * 70u) / 255u);
        board_set_rgb_led(v / 4u, v * 3u / 4u, v);
        return;
    }

    // Priority 5: Job completed banner -> subtle steady emerald glow
    if (st.job_banner[0] && strcmp(st.job_banner, loc.dismissed_job) != 0) {
        board_set_rgb_led(6, 44, 18);
        return;
    }

    // Priority 6: Music playing -> soft album-art-matched breathing desk glow (max ~22% duty)
    if (strcmp(st.m_state, "playing") == 0 && st.m_title[0]) {
        uint8_t w = tri(now, 2400u);
        uint32_t level = 14u + ((uint32_t)w * 42u) / 255u; // 14..56 / 255
        board_set_rgb_led((uint8_t)((s_art_r * level) / 255u),
                          (uint8_t)((s_art_g * level) / 255u),
                          (uint8_t)((s_art_b * level) / 255u));
        return;
    }
    if (strcmp(st.m_state, "paused") == 0 && st.m_title[0]) {
        board_set_rgb_led(10, 7, 2); // faint warm ember while paused
        return;
    }

    // Priority 7: Disconnected / waiting for USB -> slow dim amber breath
    if (!st.hub_online) {
        uint8_t w = tri(now, 2800u);
        uint8_t a = (uint8_t)(4 + (w * 26u) / 255u);
        board_set_rgb_led(a, a / 2u, 0);
        return;
    }

    // Idle healthy state -> OFF (no distracting desk blinking)
    board_set_rgb_led(0, 0, 0);
}

static void ui_task_fn(void *param) {
    (void)param;
    esp_task_wdt_add(nullptr);

    s_loc.page = PAGE_HOME;
    s_loc.prev_page = PAGE_HOME;
    s_loc.reset_reason = board_get_reset_reason_str();
    s_loc.crash_count = board_get_crash_count();

    if (!touch_hal_is_calibrated()) {
        s_loc.page = PAGE_CALIBRATE;
        s_loc.cal_step = 0;
        touch_hal_set_cal_mode(true);
    }

    uint32_t last_rev = 0xFFFFFFFFu;
    uint32_t last_sec_ms = millis();
    uint32_t boot_hold_start = 0;
    bool dirty_full = true;
    bool dirty_clear_bg = true;
    uint8_t dirty_partial = 0; // 1=music bar, 2=timer ring, 3=pc live, 4=home clock
    uint8_t last_page = (uint8_t)s_loc.page;

    while (true) {
        esp_task_wdt_reset();
        uint32_t now = millis();
        g_ui_heartbeat_ms = now;
        s_loc.now_ms = now;

        // BOOT button 4s hold recovery -> force AP setup portal
        if (board_boot_button_pressed()) {
            if (boot_hold_start == 0) boot_hold_start = now;
            else if (now - boot_hold_start >= BOOT_RECOVERY_HOLD_MS) {
                boot_hold_start = 0;
                on_portal_cb();
                dirty_full = true;
            }
        } else {
            boot_hold_start = 0;
        }

        if (s_loc.page == PAGE_CALIBRATE) {
            run_calibration_step(dirty_full);
            if (dirty_full) dirty_clear_bg = true;
        }

        if (g_portal_requested && s_loc.page != PAGE_SETUP_PORTAL) {
            s_loc.page = PAGE_SETUP_PORTAL;
            dirty_full = true;
            dirty_clear_bg = true;
        }

        // Snapshot state briefly under mutex
        bool rev_changed = false;
        if (xSemaphoreTake(g_state_mutex, pdMS_TO_TICKS(15)) == pdTRUE) {
            if (g_app_state.state_rev != last_rev) {
                last_rev = g_app_state.state_rev;
                bool can_pc_partial = (s_loc.page == PAGE_PC && s_loc.pc_deck_mode == 0 &&
                                       s_snap.hub_online == g_app_state.hub_online &&
                                       s_snap.call_active == g_app_state.call_active &&
                                       strcmp(s_snap.job_banner, g_app_state.job_banner) == 0);
                bool can_home_clock = (s_loc.page == PAGE_HOME &&
                                       strcmp(s_snap.clock_s, g_app_state.clock_s) != 0 &&
                                       s_snap.temp == g_app_state.temp &&
                                       s_snap.hub_online == g_app_state.hub_online &&
                                       s_snap.gpu_temp == g_app_state.gpu_temp &&
                                       s_snap.call_active == g_app_state.call_active &&
                                       strcmp(s_snap.m_title, g_app_state.m_title) == 0 &&
                                       strcmp(s_snap.m_state, g_app_state.m_state) == 0 &&
                                       s_snap.nidx == g_app_state.nidx &&
                                       s_snap.ncal == g_app_state.ncal);
                s_snap = g_app_state;
                rev_changed = true;
                if (can_pc_partial && !dirty_full) {
                    dirty_partial = 3;
                } else if (can_home_clock && !dirty_full) {
                    dirty_partial = 4;
                } else {
                    dirty_full = true;
                    // Same-page data refresh: never wipe entire screen to black (zero flicker!)
                    if (s_loc.page == PAGE_HOME || s_loc.page == PAGE_PC ||
                        s_loc.page == PAGE_MUSIC || s_loc.page == PAGE_MARKETS ||
                        s_loc.page == PAGE_RADAR || s_loc.page == PAGE_COMMS ||
                        s_loc.page == PAGE_WEATHER) {
                        dirty_clear_bg = false;
                    }
                }
            }
            xSemaphoreGive(g_state_mutex);
        }
        (void)rev_changed;

        // Auto-enter Standby when PC locks (privacy-safe screen; never clobbers prev_page!)
        static DeskPage s_standby_ret = PAGE_HOME;
        if (s_loc.page != PAGE_SETUP_PORTAL && s_loc.page != PAGE_CALIBRATE) {
            if (s_snap.pc_locked && now >= s_loc.standby_wake_until_ms && s_loc.page != PAGE_STANDBY) {
                s_standby_ret = s_loc.page;
                s_loc.page = PAGE_STANDBY;
                dirty_full = true;
            } else if (!s_snap.pc_locked && s_loc.page == PAGE_STANDBY) {
                s_loc.page = s_standby_ret;
                dirty_full = true;
            }
        }

        // 1 Hz housekeeping: Focus Timer tick (partial ring), live music bar (partial), Settings diag
        if (now - last_sec_ms >= 1000u) {
            last_sec_ms = now;
            s_loc.free_heap = board_get_free_heap();
            s_loc.largest_block = board_get_largest_free_block();
            s_loc.uptime_s = now / 1000u;

            if (s_snap.timer_running) {
                if (s_snap.timer_left > 0) s_snap.timer_left--;
                if (s_snap.timer_left <= 0) {
                    s_snap.timer_running = false;
                    s_snap.timer_done_alert = true;
                }
                if (xSemaphoreTake(g_state_mutex, pdMS_TO_TICKS(15)) == pdTRUE) {
                    g_app_state.timer_left = s_snap.timer_left;
                    g_app_state.timer_running = s_snap.timer_running;
                    g_app_state.timer_done_alert = s_snap.timer_done_alert;
                    xSemaphoreGive(g_state_mutex);
                }
                if (s_loc.page == PAGE_TIMER && !dirty_full) dirty_partial = 2;
            }
            if (s_loc.page == PAGE_MUSIC && strcmp(s_snap.m_state, "playing") == 0 && !dirty_full) {
                dirty_partial = 1;
            }
            if (s_loc.page == PAGE_HOME && strcmp(s_snap.m_state, "playing") == 0 && s_snap.m_title[0] && !dirty_full) {
                dirty_partial = 5;
            }
            if (s_loc.page == PAGE_SETTINGS) dirty_full = true;
        }

        // Handle touch queue events with strict page-isolation, live drag sliders,
        // long-press repeat (full vol/brightness ramp, FF/REW 10s), and fluid swipes.
        static bool s_have_down = false;
        static uint8_t s_down_page = 0;
        static int16_t s_down_x = 0, s_down_y = 0, s_cur_x = 0, s_cur_y = 0;
        static uint32_t s_down_ms = 0, s_last_rep_ms = 0, s_last_drag_cmd_ms = 0;
        static bool s_longpress_fired = false;
        static uint8_t s_drag_mode = 0; // 0=none, 1=seek, 2=vol, 3=pc_brt, 4=panel_brt

        static bool s_pending_dot_anim = false;
        static DeskPage s_dot_from = PAGE_HOME;
        static DeskPage s_dot_to = PAGE_HOME;
        bool call_visible = s_snap.call_active &&
                            (!s_loc.call_dismissed_local || strcmp(s_snap.call_id, s_loc.dismissed_call_id) != 0);

        TouchEvent ev;
        int move_x = -1;
        bool have_move = false;
        while (g_touch_queue && xQueueReceive(g_touch_queue, &ev, 0) == pdTRUE) {
            if (ev.type == TEVT_DOWN) {
                s_have_down = true;
                s_down_page = (uint8_t)s_loc.page;
                s_down_x = s_cur_x = ev.x;
                s_down_y = s_cur_y = ev.y;
                s_down_ms = now;
                s_last_rep_ms = now;
                s_longpress_fired = false;
                s_drag_mode = 0;
                if (!call_visible) {
                    if (s_loc.page == PAGE_MUSIC && ev.x >= 168 && ev.x < 466 && ev.y >= 126 && ev.y < 168 && s_snap.m_dur > 0) {
                        s_drag_mode = 1;
                    } else if (s_loc.page == PAGE_MUSIC && ev.x >= 96 && ev.x < 340 && ev.y >= 252 && ev.y < 306) {
                        s_drag_mode = 2;
                    } else if (s_loc.page == PAGE_PC && s_loc.pc_deck_mode == 1 && ev.x >= 106 && ev.x < 374 && ev.y >= 244 && ev.y < 304) {
                        s_drag_mode = 3;
                    } else if (s_loc.page == PAGE_SETTINGS && ev.x >= 102 && ev.x < 378 && ev.y >= 66 && ev.y < 122) {
                        s_drag_mode = 4;
                    }
                }
                continue;
            }
            if (ev.type == TEVT_MOVE && s_have_down) {
                s_cur_x = ev.x; s_cur_y = ev.y;
                if (s_down_page != (uint8_t)s_loc.page) continue;
                // Coalesce burst MOVE events to latest position per tick (smooth scrubbing, zero lag)
                move_x = ev.x; have_move = true;
                continue;
            }
            if (ev.type == TEVT_UP && s_have_down) {
                have_move = false;
                uint8_t dm = s_drag_mode;
                bool lp = s_longpress_fired;
                s_have_down = false;
                s_drag_mode = 0;
                s_longpress_fired = false;
                if (s_down_page != (uint8_t)s_loc.page) continue;

                // Commit final value for live drag sliders cleanly on release (supports tap-to-set too!)
                if (dm == 1 && s_snap.m_dur > 0) {
                    int pos = ((ev.x - 168) * s_snap.m_dur) / 298;
                    if (pos < 0) pos = 0;
                    if (pos > s_snap.m_dur) pos = s_snap.m_dur;
                    s_snap.m_pos = pos;
                    s_snap.m_pos_sample_ms = now;
                    g_hold_seek_until_ms = now + 1800u;
                    if (xSemaphoreTake(g_state_mutex, pdMS_TO_TICKS(10)) == pdTRUE) {
                        g_app_state.m_pos = pos;
                        g_app_state.m_pos_sample_ms = now;
                        xSemaphoreGive(g_state_mutex);
                    }
                    gfx_begin_bus(); ui_redraw_music_progress(s_snap, s_loc); gfx_end_bus();
                    enqueue_cmd(CMD_MUSIC_SEEK, pos);
                    s_loc.last_tap_ms = now;
                    continue;
                } else if (dm == 2) {
                    int v = ((ev.x - 96) * 100) / 244;
                    if (v < 0) v = 0;
                    if (v > 100) v = 100;
                    s_snap.m_vol = (uint8_t)v;
                    g_hold_vol_until_ms = now + 1800u;
                    if (xSemaphoreTake(g_state_mutex, pdMS_TO_TICKS(10)) == pdTRUE) {
                        g_app_state.m_vol = s_snap.m_vol;
                        xSemaphoreGive(g_state_mutex);
                    }
                    gfx_begin_bus(); ui_redraw_music_volume(s_snap); gfx_end_bus();
                    enqueue_cmd(CMD_MUSIC_VOL, s_snap.m_vol);
                    s_loc.last_tap_ms = now;
                    continue;
                } else if (dm == 3) {
                    int b = ((ev.x - 106) * 100) / 268;
                    if (b < 0) b = 0;
                    if (b > 100) b = 100;
                    s_snap.pc_bright = (int8_t)b;
                    g_hold_brt_until_ms = now + 1800u;
                    if (xSemaphoreTake(g_state_mutex, pdMS_TO_TICKS(10)) == pdTRUE) {
                        g_app_state.pc_bright = s_snap.pc_bright;
                        xSemaphoreGive(g_state_mutex);
                    }
                    gfx_begin_bus(); ui_redraw_pc_brightness(s_snap); gfx_end_bus();
                    enqueue_cmd(CMD_DECK_BRIGHTNESS, s_snap.pc_bright);
                    s_loc.last_tap_ms = now;
                    continue;
                } else if (dm == 4) {
                    int b = 10 + ((ev.x - 102) * 90) / 276;
                    if (b < 10) b = 10;
                    if (b > 100) b = 100;
                    s_loc.brightness = (uint8_t)b;
                    on_brightness_cb(s_loc.brightness); // Persist NVS ONLY on release!
                    gfx_begin_bus(); ui_redraw_settings_brightness(s_loc.brightness); gfx_end_bus();
                    s_loc.last_tap_ms = now;
                    continue;
                }
                if (lp) {
                    if (s_loc.page == PAGE_SETTINGS) on_brightness_cb(s_loc.brightness);
                    s_loc.last_tap_ms = now;
                    continue;
                }
                if (now - s_loc.last_tap_ms < 120u) continue;

                int dx = ev.x - s_down_x;
                int dy = ev.y - s_down_y;
                if (!call_visible) {
                    if (s_loc.page == PAGE_HOME && dy <= -56 && abs(dx) < 64) {
                        s_loc.apps_return_page = PAGE_HOME;
                        s_loc.page = PAGE_MORE;
                        s_loc.last_tap_ms = now;
                        xQueueReset(g_touch_queue);
                        s_have_down = false;
                        dirty_full = true;
                        dirty_clear_bg = true;
                        break;
                    }
                    if (s_loc.page == PAGE_MORE && dy >= 56 && abs(dx) < 64) {
                        ui_go_back(s_loc);
                        s_loc.last_tap_ms = now;
                        xQueueReset(g_touch_queue);
                        s_have_down = false;
                        dirty_full = true;
                        dirty_clear_bg = true;
                        break;
                    }
                    if (s_down_x < 48 && dx >= 52 && abs(dy) < 56 &&
                        (s_loc.page == PAGE_WEATHER || s_loc.page == PAGE_COMMS ||
                         s_loc.page == PAGE_TIMER || s_loc.page == PAGE_CLIP ||
                         s_loc.page == PAGE_PIN || s_loc.page == PAGE_SETTINGS ||
                         s_loc.page == PAGE_STOCK_DETAIL || s_loc.page == PAGE_NEWS_READER)) {
                        ui_go_back(s_loc);
                        s_loc.last_tap_ms = now;
                        xQueueReset(g_touch_queue);
                        s_have_down = false;
                        dirty_full = true;
                        dirty_clear_bg = true;
                        break;
                    }
                    if (abs(dx) >= 52 && abs(dx) * 10 > abs(dy) * 14) {
                        DeskPage from_pg = s_loc.page;
                        if (ui_handle_swipe(dx < 0 ? 1 : -1, s_snap, s_loc)) {
                            s_loc.last_tap_ms = now;
                            xQueueReset(g_touch_queue);
                            s_have_down = false;
                            dirty_full = true;
                            dirty_clear_bg = true;
                            s_pending_dot_anim = true;
                            s_dot_from = from_pg;
                            s_dot_to = s_loc.page;
                            break;
                        }
                        continue;
                    }
                }
                if (abs(dx) > 42 || abs(dy) > 42) continue;

                s_loc.last_tap_ms = now;
                DeskPage before = s_loc.page;
                bool prev_m_news = s_loc.markets_news_mode;
                bool prev_m_lose = s_loc.markets_losers;
                uint8_t prev_c_tab = s_loc.comms_tab;
                uint8_t prev_pc_mode = s_loc.pc_deck_mode;
                if (ui_handle_tap(ev.x, ev.y, s_snap, s_loc,
                                  on_brightness_cb, on_recal_cb, on_portal_cb, on_reboot_cb)) {
                    if (xSemaphoreTake(g_state_mutex, pdMS_TO_TICKS(20)) == pdTRUE) {
                        // Only write fields that UI owns or just explicitly changed (never clobber fresh Core 0 data!)
                        g_app_state.timer_preset = s_snap.timer_preset;
                        g_app_state.timer_left = s_snap.timer_left;
                        g_app_state.timer_running = s_snap.timer_running;
                        g_app_state.timer_done_alert = s_snap.timer_done_alert;
                        g_app_state.sel_clip = s_snap.sel_clip;
                        g_app_state.news_cat = s_snap.news_cat;
                        if (s_snap.news_loading) g_app_state.news_loading = true;
                        if (s_snap.detail.loading) g_app_state.detail = s_snap.detail;
                        if (s_snap.nnotifs == 0 && s_loc.page == PAGE_COMMS && s_loc.comms_tab == 2) {
                            g_app_state.nnotifs = 0; g_app_state.notif_cnt = 0;
                        }
                        if ((int32_t)(now - g_hold_vol_until_ms) < 0) g_app_state.m_vol = s_snap.m_vol;
                        if ((int32_t)(now - g_hold_play_until_ms) < 0) {
                            g_app_state.m_state[sizeof(g_app_state.m_state) - 1] = '\0';
                            strncpy(g_app_state.m_state, s_snap.m_state, sizeof(g_app_state.m_state) - 1);
                        }
                        if ((int32_t)(now - g_hold_seek_until_ms) < 0) {
                            g_app_state.m_pos = s_snap.m_pos;
                            g_app_state.m_pos_sample_ms = s_snap.m_pos_sample_ms;
                        }
                        if ((int32_t)(now - g_hold_brt_until_ms) < 0) g_app_state.pc_bright = s_snap.pc_bright;
                        if ((int32_t)(now - g_hold_mic_until_ms) < 0) g_app_state.mic_muted = s_snap.mic_muted;
                        if ((int32_t)(now - g_hold_spk_until_ms) < 0) g_app_state.spk_muted = s_snap.spk_muted;
                        xSemaphoreGive(g_state_mutex);
                    }
                    bool submode_changed = (s_loc.markets_news_mode != prev_m_news ||
                                            s_loc.markets_losers != prev_m_lose ||
                                            s_loc.comms_tab != prev_c_tab ||
                                            s_loc.pc_deck_mode != prev_pc_mode);
                    if (s_loc.page != before) {
                        xQueueReset(g_touch_queue);
                        s_have_down = false;
                        dirty_full = true;
                        dirty_clear_bg = true;
                        break;
                    }
                    dirty_full = true;
                    dirty_clear_bg = submode_changed;
                }
            }
        }

        // Apply coalesced latest MOVE position once per UI tick (prevents slider lag!)
        if (have_move && s_have_down && s_down_page == (uint8_t)s_loc.page) {
            if (s_drag_mode == 1 && s_snap.m_dur > 0) {
                int pos = ((move_x - 168) * s_snap.m_dur) / 298;
                if (pos < 0) pos = 0;
                if (pos > s_snap.m_dur) pos = s_snap.m_dur;
                s_snap.m_pos = pos;
                s_snap.m_pos_sample_ms = now;
                g_hold_seek_until_ms = now + 1800u;
                gfx_begin_bus(); ui_redraw_music_progress(s_snap, s_loc); gfx_end_bus();
            } else if (s_drag_mode == 2) {
                int v = ((move_x - 96) * 100) / 244;
                if (v < 0) v = 0;
                if (v > 100) v = 100;
                s_snap.m_vol = (uint8_t)v;
                g_hold_vol_until_ms = now + 1800u;
                gfx_begin_bus(); ui_redraw_music_volume(s_snap); gfx_end_bus();
                if (now - s_last_drag_cmd_ms >= 120u) {
                    s_last_drag_cmd_ms = now;
                    enqueue_cmd(CMD_MUSIC_VOL, v);
                }
            } else if (s_drag_mode == 3) {
                int b = ((move_x - 106) * 100) / 268;
                if (b < 0) b = 0;
                if (b > 100) b = 100;
                s_snap.pc_bright = (int8_t)b;
                g_hold_brt_until_ms = now + 1800u;
                gfx_begin_bus(); ui_redraw_pc_brightness(s_snap); gfx_end_bus();
                if (now - s_last_drag_cmd_ms >= 140u) {
                    s_last_drag_cmd_ms = now;
                    enqueue_cmd(CMD_DECK_BRIGHTNESS, b);
                }
            } else if (s_drag_mode == 4) {
                int b = 10 + ((move_x - 102) * 90) / 276;
                if (b < 10) b = 10;
                if (b > 100) b = 100;
                s_loc.brightness = (uint8_t)b;
                board_set_backlight_pct(s_loc.brightness); // Live PWM only; NVS saved on TEVT_UP!
                gfx_begin_bus(); ui_redraw_settings_brightness(s_loc.brightness); gfx_end_bus();
            }
        }

        // Long-press repeat engine (450ms hold -> smooth ramp every 150ms)
        if (!call_visible && s_have_down && s_drag_mode == 0 && s_down_page == (uint8_t)s_loc.page &&
            (now - s_down_ms >= 450u) && (now - s_last_rep_ms >= 150u)) {
            if (s_loc.page == PAGE_MUSIC) {
                if (s_cur_x >= 22 && s_cur_x < 82 && s_cur_y >= 261 && s_cur_y < 301) {
                    s_longpress_fired = true; s_last_rep_ms = now;
                    int v = (int)s_snap.m_vol - 10; if (v < 0) v = 0;
                    s_snap.m_vol = (uint8_t)v; g_hold_vol_until_ms = now + 1800u;
                    if (xSemaphoreTake(g_state_mutex, pdMS_TO_TICKS(10)) == pdTRUE) { g_app_state.m_vol = s_snap.m_vol; xSemaphoreGive(g_state_mutex); }
                    enqueue_cmd(CMD_MUSIC_VOL, v);
                    gfx_begin_bus(); ui_redraw_music_volume(s_snap); gfx_end_bus();
                } else if (s_cur_x >= 398 && s_cur_x < 458 && s_cur_y >= 261 && s_cur_y < 301) {
                    s_longpress_fired = true; s_last_rep_ms = now;
                    int v = (int)s_snap.m_vol + 10; if (v > 100) v = 100;
                    s_snap.m_vol = (uint8_t)v; g_hold_vol_until_ms = now + 1800u;
                    if (xSemaphoreTake(g_state_mutex, pdMS_TO_TICKS(10)) == pdTRUE) { g_app_state.m_vol = s_snap.m_vol; xSemaphoreGive(g_state_mutex); }
                    enqueue_cmd(CMD_MUSIC_VOL, v);
                    gfx_begin_bus(); ui_redraw_music_volume(s_snap); gfx_end_bus();
                } else if (s_snap.m_dur > 0 && s_cur_x >= 168 && s_cur_x < 256 && s_cur_y >= 184 && s_cur_y < 242) {
                    s_longpress_fired = true; s_last_rep_ms = now;
                    int pos = s_snap.m_pos - 10; if (pos < 0) pos = 0;
                    s_snap.m_pos = pos; s_snap.m_pos_sample_ms = now;
                    g_hold_seek_until_ms = now + 1800u;
                    if (xSemaphoreTake(g_state_mutex, pdMS_TO_TICKS(10)) == pdTRUE) { g_app_state.m_pos = pos; g_app_state.m_pos_sample_ms = now; xSemaphoreGive(g_state_mutex); }
                    enqueue_cmd(CMD_MUSIC_SEEK, pos);
                    gfx_begin_bus(); ui_redraw_music_progress(s_snap, s_loc); gfx_end_bus();
                } else if (s_snap.m_dur > 0 && s_cur_x >= 378 && s_cur_x < 466 && s_cur_y >= 184 && s_cur_y < 242) {
                    s_longpress_fired = true; s_last_rep_ms = now;
                    int pos = s_snap.m_pos + 10; if (pos > s_snap.m_dur) pos = s_snap.m_dur;
                    s_snap.m_pos = pos; s_snap.m_pos_sample_ms = now;
                    g_hold_seek_until_ms = now + 1800u;
                    if (xSemaphoreTake(g_state_mutex, pdMS_TO_TICKS(10)) == pdTRUE) { g_app_state.m_pos = pos; g_app_state.m_pos_sample_ms = now; xSemaphoreGive(g_state_mutex); }
                    enqueue_cmd(CMD_MUSIC_SEEK, pos);
                    gfx_begin_bus(); ui_redraw_music_progress(s_snap, s_loc); gfx_end_bus();
                }
            } else if (s_loc.page == PAGE_PC && s_loc.pc_deck_mode == 1) {
                if (s_cur_x >= 22 && s_cur_x < 90 && s_cur_y >= 246 && s_cur_y < 296) {
                    s_longpress_fired = true; s_last_rep_ms = now;
                    int b = (s_snap.pc_bright >= 0 ? s_snap.pc_bright : 50) - 12; if (b < 0) b = 0;
                    s_snap.pc_bright = (int8_t)b; g_hold_brt_until_ms = now + 1800u;
                    if (xSemaphoreTake(g_state_mutex, pdMS_TO_TICKS(10)) == pdTRUE) { g_app_state.pc_bright = s_snap.pc_bright; xSemaphoreGive(g_state_mutex); }
                    enqueue_cmd(CMD_DECK_BRIGHTNESS, b);
                    gfx_begin_bus(); ui_redraw_pc_brightness(s_snap); gfx_end_bus();
                } else if (s_cur_x >= 390 && s_cur_x < 458 && s_cur_y >= 246 && s_cur_y < 296) {
                    s_longpress_fired = true; s_last_rep_ms = now;
                    int b = (s_snap.pc_bright >= 0 ? s_snap.pc_bright : 50) + 12; if (b > 100) b = 100;
                    s_snap.pc_bright = (int8_t)b; g_hold_brt_until_ms = now + 1800u;
                    if (xSemaphoreTake(g_state_mutex, pdMS_TO_TICKS(10)) == pdTRUE) { g_app_state.pc_bright = s_snap.pc_bright; xSemaphoreGive(g_state_mutex); }
                    enqueue_cmd(CMD_DECK_BRIGHTNESS, b);
                    gfx_begin_bus(); ui_redraw_pc_brightness(s_snap); gfx_end_bus();
                }
            } else if (s_loc.page == PAGE_SETTINGS) {
                if (s_cur_x >= 22 && s_cur_x < 86 && s_cur_y >= 69 && s_cur_y < 119) {
                    s_longpress_fired = true; s_last_rep_ms = now;
                    int b = (int)s_loc.brightness - 12; if (b < 10) b = 10;
                    s_loc.brightness = (uint8_t)b; board_set_backlight_pct(s_loc.brightness);
                    gfx_begin_bus(); ui_redraw_settings_brightness(s_loc.brightness); gfx_end_bus();
                } else if (s_cur_x >= 394 && s_cur_x < 458 && s_cur_y >= 69 && s_cur_y < 119) {
                    s_longpress_fired = true; s_last_rep_ms = now;
                    int b = (int)s_loc.brightness + 12; if (b > 100) b = 100;
                    s_loc.brightness = (uint8_t)b; board_set_backlight_pct(s_loc.brightness);
                    gfx_begin_bus(); ui_redraw_settings_brightness(s_loc.brightness); gfx_end_bus();
                }
            }
        }

        if ((uint8_t)s_loc.page != last_page) {
            last_page = (uint8_t)s_loc.page;
            if (g_touch_queue) xQueueReset(g_touch_queue);
            s_have_down = false;
            dirty_full = true;
            dirty_clear_bg = true;
        }
        g_active_page = last_page;

        if (dirty_full) {
            bool clr = dirty_clear_bg;
            dirty_full = false;
            dirty_clear_bg = false;
            dirty_partial = 0;
            gfx_begin_bus();
            ui_render_page(s_snap, s_loc, clr);
            gfx_end_bus();
            if (s_pending_dot_anim) {
                s_pending_dot_anim = false;
                gfx_begin_bus();
                ui_animate_page_dots(s_dot_from, s_dot_to);
                gfx_end_bus();
            }
        } else if (dirty_partial != 0) {
            uint8_t dp = dirty_partial;
            dirty_partial = 0;
            gfx_begin_bus();
            if (dp == 1) ui_redraw_music_progress(s_snap, s_loc);
            else if (dp == 2) ui_redraw_timer_ring(s_snap);
            else if (dp == 3) ui_redraw_pc_live_metrics(s_snap);
            else if (dp == 4) ui_redraw_home_clock(s_snap);
            else if (dp == 5) ui_redraw_home_music_bar(s_snap, s_loc);
            gfx_end_bus();
        }
        update_rgb_led(s_snap, s_loc, now);
        vTaskDelay(pdMS_TO_TICKS(UI_IDLE_TICK_MS));
    }
}

bool ui_task_start(void) {
    BaseType_t ok = xTaskCreatePinnedToCore(
        ui_task_fn, "cyd_ui", UI_TASK_STACK, nullptr,
        UI_TASK_PRIO, nullptr, UI_TASK_CORE);
    return ok == pdPASS;
}
#endif
