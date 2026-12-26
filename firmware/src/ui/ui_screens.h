#pragma once
#include <stdint.h>
#include <stdbool.h>
#include "app_state.h"

struct UiLocal {
    DeskPage page;
    DeskPage prev_page;
    DeskPage apps_return_page; // remembers which page opened Apps (Close target)
    bool markets_losers;       // false=gainers, true=losers
    bool markets_news_mode;   // false=quotes, true=news list
    uint8_t markets_news_sel; // opened news reader index
    uint8_t radar_sel;        // selected aircraft index
    uint8_t pc_deck_mode;     // 0=LIVE, 1=DECK
    uint8_t comms_tab;        // 0=MEETS, 1=TASKS, 2=ALERTS
    uint8_t brightness;       // 10..100 local panel brightness
    bool call_dismissed_local;
    char dismissed_call_id[12];
    uint32_t standby_wake_until_ms;
    bool standby_forced_off;
    uint32_t last_tap_ms;
    int16_t cal_step;         // 0..4 during calibration
    bool cal_error;
    char dismissed_job[48];
    uint32_t now_ms;
    uint32_t free_heap;
    uint32_t largest_block;
    uint32_t uptime_s;
    const char *reset_reason;
    uint32_t crash_count;
};

// Render active page (clear_bg=true on page switches, false on quiet in-place data updates)
void ui_render_page(const AppState &st, const UiLocal &loc, bool clear_bg = true);

// Targeted partial dirty-region updates (zero full-screen flash)
void ui_redraw_music_progress(const AppState &st, const UiLocal &loc);
void ui_redraw_home_music_bar(const AppState &st, const UiLocal &loc);
void ui_redraw_music_volume(const AppState &st);
void ui_redraw_pc_brightness(const AppState &st);
void ui_redraw_settings_brightness(uint8_t pct);
void ui_redraw_timer_ring(const AppState &st);
void ui_redraw_pc_live_metrics(const AppState &st);
void ui_redraw_home_clock(const AppState &st);

// Subtle cubic ease-out pill glide along bottom page indicator dots
void ui_animate_page_dots(DeskPage from_page, DeskPage to_page);

void ui_render_call_overlay(const AppState &st);
void ui_render_job_toast(const AppState &st);

// Go back consistently (returns to Apps when opened from Apps, else Home/Markets)
void ui_go_back(UiLocal &loc);

// Swipe primary page left/right (+1 = next, -1 = prev). Returns true if page changed.
bool ui_handle_swipe(int dir, const AppState &st, UiLocal &loc);

// Route tap (x, y). Returns true if UI redraw needed.
bool ui_handle_tap(int x, int y, AppState &st, UiLocal &loc,
                   void (*on_brightness)(uint8_t),
                   void (*on_recalibrate)(void),
                   void (*on_portal)(void),
                   void (*on_reboot)(void));
