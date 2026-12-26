// Calm Spatial Obsidian UI for 3.5" 480x320 ST7796 resistive touch
// Dock-free full-canvas design: every button >= 42-86px, bold legibility, zero clutter.
#include "ui_screens.h"
#include "glass_gfx.h"
#include "qr.h"
#include "cyd_config.h"
#include <stdio.h>
#include <string.h>
#include <math.h>
#include <stdlib.h>

static inline bool hit(int tx, int ty, int x, int y, int w, int h) {
    return tx >= x && tx < x + w && ty >= y && ty < y + h;
}

static void fmt_mmss(char *out, size_t n, int secs) {
    if (secs < 0) secs = 0;
    snprintf(out, n, "%02d:%02d", secs / 60, secs % 60);
}

static void fmt_num_short(char *out, size_t n, float v) {
    long iv = (long)lroundf(v);
    if (iv >= 10000000L) snprintf(out, n, "%.1fCr", v / 1e7f);
    else if (iv >= 100000L) snprintf(out, n, "%.1fL", v / 1e5f);
    else snprintf(out, n, "%.0f", v);
}

static inline uint16_t link_color(const AppState &st) {
    return st.hub_online ? Col::EMERALD : (st.wifi_up ? Col::AMBER : Col::CORAL);
}

static inline const char *link_label(const AppState &st) {
    bool is_usb = (strcmp(st.ip_str, "USB-COM") == 0);
    if (st.hub_online) return is_usb ? "USB" : "Live";
    if (st.wifi_up) return "Hub?";
    return is_usb ? "Wait" : "Off";
}

static inline const char *back_label(const UiLocal &loc) {
    return (loc.prev_page == PAGE_MORE) ? "Apps" : "Home";
}

void ui_go_back(UiLocal &loc) {
    if (loc.page == PAGE_STOCK_DETAIL) {
        loc.page = PAGE_MARKETS;
        loc.markets_news_mode = false;
    } else if (loc.page == PAGE_NEWS_READER) {
        loc.page = PAGE_MARKETS;
        loc.markets_news_mode = true;
    } else if (loc.page == PAGE_MORE) {
        loc.page = (loc.apps_return_page == PAGE_MORE) ? PAGE_HOME : loc.apps_return_page;
    } else if (loc.prev_page == PAGE_MORE) {
        loc.page = PAGE_MORE;
    } else {
        loc.page = PAGE_HOME;
    }
}

static inline void hold_flag(volatile uint32_t &dst, uint32_t now_ms, uint32_t dur_ms = 1800u) {
#if defined(ESP_PLATFORM) || defined(ARDUINO)
    dst = now_ms + dur_ms;
#else
    (void)&dst; (void)now_ms; (void)dur_ms;
#endif
}

// Consistent airy header on non-Home screens (y=8..50, generous >=96x42 nav pill)
static void draw_header(const char *back_lbl, int back_w, const char *title,
                        const char *right_lbl = nullptr, int right_w = 108,
                        uint16_t right_fill = Col::SURF_2, uint16_t right_fg = Col::TXT_PRI,
                        uint16_t right_border = Col::BORDER_HI) {
    ui_pill(12, 8, back_w, 42, Col::SURF_2, Col::TXT_PRI, nullptr, UF_SM, Col::BORDER);
    glass_push_surface(12, 8, back_w, 42, 21, Col::SURF_2);
    draw_chevron_left(28, 29, Col::TXT_SEC);
    int th = gfx_text_height(UF_SM);
    text_fit(38, 8 + (42 - th) / 2, back_w - 30, back_lbl, UF_SM, Col::TXT_PRI, UA_LEFT);
    glass_pop_surface();

    if (title && title[0]) {
        int tx = 12 + back_w + 14;
        int max_tw = (right_lbl && right_lbl[0]) ? (DISPLAY_W - 12 - right_w - 10 - tx) : (DISPLAY_W - 14 - tx);
        int mt = gfx_text_height(UF_MD);
        text_fit(tx, 8 + (42 - mt) / 2, max_tw, title, UF_MD, Col::TXT_PRI, UA_LEFT);
    }
    if (right_lbl && right_lbl[0]) {
        ui_pill(DISPLAY_W - 12 - right_w, 8, right_w, 42, right_fill, right_fg, right_lbl, UF_SM, right_border);
    }
}

static void draw_home_clock_block(const AppState &st) {
    draw_backdrop_rect(12, 8, 228, 104);
    const char *clk = st.clock_s[0] ? st.clock_s : "--:--";
    gfx_draw_text_raw(16, 12, clk, UF_XL, Col::TXT_PRI, UA_LEFT);
    const char *dt = st.date_s[0] ? st.date_s : "No date";
    text_fit(18, 82, 134, dt, UF_SM, Col::TXT_SEC, UA_LEFT);
    int dw = gfx_text_width(dt, UF_SM);
    if (dw > 134) dw = 134;
    uint16_t lc = link_color(st);
    int dot_x = 18 + dw + 12;
    fill_circle_blend(dot_x, 91, 4, lc, 255);
    gfx_draw_text_raw(dot_x + 9, 82, link_label(st), UF_SM, st.hub_online ? Col::TXT_DIM : lc, UA_LEFT);
}

// ========================================================================= HOME (Dock-free!)
static void draw_home(const AppState &st, const UiLocal &loc) {
    draw_home_clock_block(st);

    // Weather Hero (14,118, 220x188) — huge tap target
    ui_card(14, 118, 220, 188, 20, Col::SURF_1, Col::BORDER);
    glass_push_surface(14, 118, 220, 188, 20, Col::SURF_1);
    if (st.has_weather) {
        draw_weather_icon(62, 174, 62, st.cond, st.is_day != 0);
        char tbuf[16]; snprintf(tbuf, sizeof(tbuf), "%d", (int)st.temp);
        gfx_draw_text_raw(106, 136, tbuf, UF_XL, Col::TXT_PRI, UA_LEFT);
        draw_degree(112 + gfx_text_width(tbuf, UF_XL), 148, 5, Col::TXT_SEC);
        text_fit(28, 214, 192, st.desc[0] ? st.desc : st.cond, UF_MD, Col::TXT_PRI, UA_LEFT);
        char meta[48];
        snprintf(meta, sizeof(meta), "Feels %d  |  Hum %d%%", (int)st.feels, (int)st.hum);
        text_fit(28, 246, 192, meta, UF_SM, Col::TXT_SEC, UA_LEFT);
        char air[48];
        if (st.has_air) snprintf(air, sizeof(air), "PM2.5  %d   %s", (int)st.pm25, st.air_desc);
        else snprintf(air, sizeof(air), "%s", st.place);
        text_fit(28, 274, 192, air, UF_XS, Col::TXT_DIM, UA_LEFT);
    } else {
        gfx_draw_text_raw(28, 146, "--", UF_XL, Col::TXT_DIM, UA_LEFT);
        text_fit(28, 224, 192, st.hub_err[0] ? st.hub_err : "Waiting for hub", UF_SM, Col::TXT_SEC, UA_LEFT);
        gfx_draw_text_raw(28, 256, "Connect USB or Wi-Fi", UF_XS, Col::TXT_DIM, UA_LEFT);
    }
    glass_pop_surface();

    // Media / PC Card (246,14, 220x144)
    ui_card(246, 14, 220, 144, 20, Col::SURF_1, Col::BORDER);
    glass_push_surface(246, 14, 220, 144, 20, Col::SURF_1);
    bool playing = (strcmp(st.m_state, "playing") == 0 || strcmp(st.m_state, "paused") == 0) && st.m_title[0];
    if (playing) {
        if (g_album_art_ready) {
            draw_rounded_bitmap_rgb565(260, 28, 56, 56, 12, g_album_art, ART_SIZE);
        } else {
            ui_card(260, 28, 56, 56, 12, Col::SURF_2, 0);
            draw_nav_icon(288, 56, 2, Col::TXT_SEC);
        }
        text_fit(326, 28, 128, st.m_title, UF_SM, Col::TXT_PRI, UA_LEFT);
        text_fit(326, 50, 128, st.m_artist[0] ? st.m_artist : st.m_app, UF_XS, Col::TXT_DIM, UA_LEFT);
        bool is_play = (strcmp(st.m_state, "playing") == 0);
        int pos = st.m_pos;
        if (is_play && loc.now_ms > st.m_pos_sample_ms) pos += (int)((loc.now_ms - st.m_pos_sample_ms) / 1000u);
        int pct = (st.m_dur > 0) ? (pos * 100 / st.m_dur) : 0;
        glass_bar(326, 74, 126, 5, pct, Col::WHITE);

        // Two HUGE thumb-friendly media controls (94x48 and 90x48!)
        ui_card(260, 96, 94, 48, 24, is_play ? Col::WHITE : Col::SURF_2, is_play ? 0 : Col::BORDER_HI);
        draw_media_glyph(307, 120, is_play ? 2 : 1, is_play ? Col::DARK_INK : Col::TXT_PRI);
        ui_card(362, 96, 90, 48, 24, Col::SURF_2, Col::BORDER_HI);
        draw_media_glyph(407, 120, 3, Col::TXT_PRI);
    } else {
        gfx_draw_text_raw(262, 26, "PC", UF_XS, Col::TXT_DIM, UA_LEFT);
        if (st.has_pc) {
            char gb[16]; snprintf(gb, sizeof(gb), "%d", (int)st.gpu_temp);
            gfx_draw_text_raw(262, 46, gb, UF_LG, Col::TXT_PRI, UA_LEFT);
            draw_degree(266 + gfx_text_width(gb, UF_LG), 52, 3, Col::TXT_SEC);
            char fps[16]; snprintf(fps, sizeof(fps), "%d FPS", (int)st.fps);
            gfx_draw_text_raw(450, 56, fps, UF_SM, Col::TXT_SEC, UA_RIGHT);
            char gl[24]; snprintf(gl, sizeof(gl), "GPU %d%%", (int)st.gpu_load);
            gfx_draw_text_raw(262, 92, gl, UF_XS, Col::TXT_SEC, UA_LEFT);
            glass_bar(330, 97, 120, 6, st.gpu_load, st.gpu_temp >= 80 ? Col::CORAL : Col::WHITE);
            char cl[24]; snprintf(cl, sizeof(cl), "CPU %d%%", (int)st.cpu_load);
            gfx_draw_text_raw(262, 118, cl, UF_XS, Col::TXT_SEC, UA_LEFT);
            glass_bar(330, 123, 120, 6, st.cpu_load, Col::ACCENT);
        } else {
            gfx_draw_text_raw(262, 64, "Offline", UF_MD, Col::TXT_DIM, UA_LEFT);
        }
    }
    glass_pop_surface();

    // Markets Pulse (246,168, 220x76)
    ui_card(246, 168, 220, 76, 18, Col::SURF_1, Col::BORDER);
    glass_push_surface(246, 168, 220, 76, 18, Col::SURF_1);
    if (st.nidx > 0) {
        const StockQuote &q = st.idx[0];
        bool up = q.pct >= 0.0f;
        uint16_t qc = up ? Col::EMERALD : Col::CORAL;
        text_fit(262, 180, 110, q.name, UF_XS, Col::TXT_DIM, UA_LEFT);
        char vb[20]; snprintf(vb, sizeof(vb), "%.0f", q.value);
        gfx_draw_text_raw(262, 200, vb, UF_MD, Col::TXT_PRI, UA_LEFT);
        char pb[16]; snprintf(pb, sizeof(pb), "%+.2f%%", q.pct);
        ui_badge(376, 198, 76, 26, up ? Col::EMERALD_BG : Col::CORAL_BG, qc, pb, UF_XS);
    } else {
        gfx_draw_text_raw(262, 180, "Markets", UF_XS, Col::TXT_DIM, UA_LEFT);
        gfx_draw_text_raw(262, 202, "--", UF_MD, Col::TXT_DIM, UA_LEFT);
    }
    glass_pop_surface();

    // Bottom-right row: Next Event chip + generous Apps trigger pill
    ui_card(246, 254, 116, 52, 18, Col::SURF_1, Col::BORDER);
    glass_push_surface(246, 254, 116, 52, 18, Col::SURF_1);
    if (st.ncal > 0) {
        text_fit(258, 262, 92, st.cal[0].time, UF_XS, Col::TXT_DIM, UA_LEFT);
        text_fit(258, 279, 92, st.cal[0].title, UF_SM, Col::TXT_PRI, UA_LEFT);
    } else {
        gfx_draw_text_raw(258, 262, "Agenda", UF_XS, Col::TXT_DIM, UA_LEFT);
        gfx_draw_text_raw(258, 279, "Clear", UF_SM, Col::TXT_SEC, UA_LEFT);
    }
    if (st.notif_cnt > 0) fill_circle_blend(350, 267, 4, Col::CORAL, 255);
    glass_pop_surface();

    // Prominent Apps button (96x52)
    ui_pill(370, 254, 96, 52, Col::SURF_3, Col::WHITE, nullptr, UF_SM, Col::BORDER_HI);
    glass_push_surface(370, 254, 96, 52, 26, Col::SURF_3);
    draw_apps_grid_icon(394, 280, Col::WHITE);
    int ah = gfx_text_height(UF_SM);
    gfx_draw_text_raw(410, 254 + (52 - ah) / 2, "Apps", UF_SM, Col::WHITE, UA_LEFT);
    glass_pop_surface();
}

// ========================================================================= APPS (4x3 full-screen grid)
static void draw_more(const AppState &st, const UiLocal &loc) {
    int mt = gfx_text_height(UF_MD);
    gfx_draw_text_raw(16, 8 + (42 - mt) / 2, "Apps", UF_MD, Col::TXT_PRI, UA_LEFT);
    uint16_t lc = link_color(st);
    fill_circle_blend(84, 29, 4, lc, 255);
    gfx_draw_text_raw(94, 8 + (42 - gfx_text_height(UF_SM)) / 2, link_label(st), UF_SM, Col::TXT_DIM, UA_LEFT);
    ui_pill(368, 8, 100, 42, Col::SURF_2, Col::TXT_PRI, "Close", UF_SM, Col::BORDER_HI);

    static const char *const kNames[12] = {
        "Home", "PC", "Media", "Markets",
        "Radar", "Weather", "Comms", "Timer",
        "Clipboard", "Pinned", "Settings", "Sync"
    };
    static const DeskPage kPages[11] = {
        PAGE_HOME, PAGE_PC, PAGE_MUSIC, PAGE_MARKETS,
        PAGE_RADAR, PAGE_WEATHER, PAGE_COMMS, PAGE_TIMER,
        PAGE_CLIP, PAGE_PIN, PAGE_SETTINGS
    };
    for (int i = 0; i < 12; i++) {
        int col = i % 4;
        int row = i / 4;
        int x = 11 + col * 117;
        int y = 58 + row * 86;
        bool active = (i < 11 && loc.apps_return_page == kPages[i]);
        uint16_t fill = active ? Col::SURF_3 : Col::SURF_1;
        uint16_t bdr  = active ? Col::BORDER_HI : Col::BORDER;
        ui_card(x, y, 107, 76, 16, fill, bdr);
        glass_push_surface(x, y, 107, 76, 16, fill);
        draw_nav_icon(x + 53, y + 27, i, active ? Col::WHITE : Col::TXT_SEC);
        if (i == 6 && st.notif_cnt > 0) fill_circle_blend(x + 71, y + 18, 4, Col::CORAL, 255);
        if (i == 7 && st.timer_running) fill_circle_blend(x + 71, y + 18, 4, Col::EMERALD, 255);
        text_fit(x + 53, y + 48, 95, kNames[i], UF_SM, active ? Col::WHITE : Col::TXT_PRI, UA_CENTER);
        glass_pop_surface();
    }
}

// ========================================================================= MARKETS (1-col spacious!)
static void draw_markets(const AppState &st, const UiLocal &loc) {
    if (!loc.markets_news_mode) {
        draw_header(back_label(loc), 92, nullptr, "News", 96, Col::SURF_2, Col::TXT_PRI, Col::BORDER_HI);
        // Symmetric Gainers / Losers pill toggle inside header
        ui_pill(118, 8, 116, 42, !loc.markets_losers ? Col::WHITE : Col::SURF_2,
                !loc.markets_losers ? Col::DARK_INK : Col::TXT_SEC, "Gainers", UF_SM,
                !loc.markets_losers ? 0 : Col::BORDER);
        ui_pill(244, 8, 116, 42, loc.markets_losers ? Col::WHITE : Col::SURF_2,
                loc.markets_losers ? Col::DARK_INK : Col::TXT_SEC, "Losers", UF_SM,
                loc.markets_losers ? 0 : Col::BORDER);

        const StockQuote *list = loc.markets_losers ? st.lose : st.win;
        int cnt = loc.markets_losers ? st.nlose : st.nwin;
        if (cnt == 0) { list = st.stk; cnt = st.nstk; }
        if (cnt > 4) cnt = 4;
        if (cnt == 0) {
            gfx_draw_text_raw(240, 168, "No quotes yet", UF_MD, Col::TXT_DIM, UA_CENTER);
            return;
        }
        for (int i = 0; i < cnt; i++) {
            const StockQuote &q = list[i];
            int ry = 60 + i * 63;
            bool up = q.pct >= 0.0f;
            uint16_t qc = up ? Col::EMERALD : Col::CORAL;
            ui_card(12, ry, 456, 56, 14, Col::SURF_1, Col::BORDER);
            glass_push_surface(12, ry, 456, 56, 14, Col::SURF_1);
            text_fit(26, ry + 8, 180, q.name, UF_MD, Col::TXT_PRI, UA_LEFT);
            char vb[20]; snprintf(vb, sizeof(vb), "%.2f", q.value);
            gfx_draw_text_raw(26, ry + 32, vb, UF_SM, Col::TXT_SEC, UA_LEFT);
            if (q.nspark >= 2) glass_sparkline(238, ry + 12, 110, 32, q.spark, q.nspark, qc, true);
            char pb[16]; snprintf(pb, sizeof(pb), "%+.2f%%", q.pct);
            ui_badge(368, ry + 13, 86, 30, up ? Col::EMERALD_BG : Col::CORAL_BG, qc, pb, UF_SM);
            glass_pop_surface();
        }
    } else {
        uint8_t cat = st.news_cat < 6 ? st.news_cat : 0;
        draw_header("Quotes", 104, kNewsTitles[cat], "Next Cat", 112, Col::SURF_2, Col::TXT_PRI, Col::BORDER_HI);
        if (st.news_loading) {
            gfx_draw_text_raw(240, 168, "Loading news...", UF_MD, Col::TXT_SEC, UA_CENTER);
        } else if (st.news_failed || st.nnews == 0) {
            gfx_draw_text_raw(240, 168, "No headlines", UF_MD, Col::TXT_DIM, UA_CENTER);
        } else {
            int show = st.nnews < 3 ? st.nnews : 3;
            for (int i = 0; i < show; i++) {
                int ry = 60 + i * 84;
                ui_card(12, ry, 456, 76, 16, Col::SURF_1, Col::BORDER);
                glass_push_surface(12, ry, 456, 76, 16, Col::SURF_1);
                text_wrap(26, ry + 10, 428, 2, 20, st.news[i].title, UF_SM, Col::TXT_PRI);
                char meta[40]; snprintf(meta, sizeof(meta), "%s  |  %s", st.news[i].source, st.news[i].age);
                gfx_draw_text_raw(26, ry + 52, meta, UF_XS, Col::TXT_DIM, UA_LEFT);
                glass_pop_surface();
            }
        }
    }
}

// ========================================================================= NEWS READER
static void draw_news_reader(const AppState &st, const UiLocal &loc) {
    uint8_t cat = st.news_cat < 6 ? st.news_cat : 0;
    draw_header("News", 92, kNewsTitles[cat]);
    ui_card(12, 60, 456, 246, 18, Col::SURF_1, Col::BORDER);
    glass_push_surface(12, 60, 456, 246, 18, Col::SURF_1);
    if (loc.markets_news_sel < st.nnews) {
        const NewsEntry &n = st.news[loc.markets_news_sel];
        char meta[48]; snprintf(meta, sizeof(meta), "%s  |  %s", n.source, n.age);
        gfx_draw_text_raw(28, 76, meta, UF_XS, Col::TXT_DIM, UA_LEFT);
        text_wrap(28, 98, 424, 3, 25, n.title, UF_MD, Col::TXT_PRI);
        gfx_fill_rect(28, 178, 424, 1, Col::HAIRLINE);
        text_wrap(28, 192, 424, 5, 20, n.summary[0] ? n.summary : "No summary available.", UF_SM, Col::TXT_SEC);
    }
    glass_pop_surface();
}

// ========================================================================= STOCK DETAIL
static void draw_stock_detail(const AppState &st) {
    const StockDetail &d = st.detail;
    draw_header("Markets", 112, d.name[0] ? d.name : d.sym);
    bool up = d.pct >= 0.0f;
    uint16_t ac = up ? Col::EMERALD : Col::CORAL;

    ui_card(12, 60, 456, 246, 18, Col::SURF_1, Col::BORDER);
    glass_push_surface(12, 60, 456, 246, 18, Col::SURF_1);
    if (d.loading) {
        gfx_draw_text_raw(240, 170, "Loading chart...", UF_MD, Col::TXT_SEC, UA_CENTER);
    } else if (d.failed || !d.valid) {
        gfx_draw_text_raw(240, 170, "Unavailable", UF_MD, Col::CORAL, UA_CENTER);
    } else {
        char pr[24]; snprintf(pr, sizeof(pr), "%.2f", d.price);
        gfx_draw_text_raw(26, 70, pr, UF_LG, Col::TXT_PRI, UA_LEFT);
        char chg[28]; snprintf(chg, sizeof(chg), "%+.2f%%", d.pct);
        ui_badge(26 + gfx_text_width(pr, UF_LG) + 12, 74, 78, 26,
                 up ? Col::EMERALD_BG : Col::CORAL_BG, ac, chg, UF_XS);

        static const char *const kRng[4] = {"1D", "1W", "1M", "1Y"};
        for (int i = 0; i < 4; i++) {
            bool act = (d.range == i);
            ui_pill(256 + i * 51, 68, 46, 40, act ? Col::WHITE : Col::SURF_2,
                    act ? Col::DARK_INK : Col::TXT_SEC, kRng[i], UF_SM, act ? 0 : Col::BORDER);
        }

        glass_area_chart(26, 120, 428, 120, d.pts, d.npts, d.prev_pt, ac);
        text_fit(26, 244, 100, d.labels[0], UF_XS, Col::TXT_DIM, UA_LEFT);
        text_fit(240, 244, 100, d.labels[1], UF_XS, Col::TXT_DIM, UA_CENTER);
        text_fit(454, 244, 100, d.labels[2], UF_XS, Col::TXT_DIM, UA_RIGHT);

        char s1[24], s2[24], s3[28], s4[24], vb[16];
        fmt_num_short(vb, sizeof(vb), d.vol);
        snprintf(s1, sizeof(s1), "Open %.0f", d.open);
        snprintf(s2, sizeof(s2), "Prev %.0f", d.prev_close);
        snprintf(s3, sizeof(s3), "H/L %.0f/%.0f", d.high, d.low);
        snprintf(s4, sizeof(s4), "Vol %s", vb);
        gfx_draw_text_raw(26, 274, s1, UF_SM, Col::TXT_SEC, UA_LEFT);
        gfx_draw_text_raw(134, 274, s2, UF_SM, Col::TXT_SEC, UA_LEFT);
        gfx_draw_text_raw(246, 274, s3, UF_SM, Col::TXT_SEC, UA_LEFT);
        gfx_draw_text_raw(454, 274, s4, UF_SM, Col::TXT_SEC, UA_RIGHT);
    }
    glass_pop_surface();
}

// ========================================================================= RADAR (Big scope + Prev/Next!)
static void draw_radar(const AppState &st, const UiLocal &loc) {
    char t[28]; snprintf(t, sizeof(t), "Radar  (%d)", (int)st.naircraft);
    draw_header(back_label(loc), 92, t, "Refresh", 104);

    // Big clean radar scope (12,60, 248x246)
    ui_card(12, 60, 248, 246, 20, Col::SURF_1, Col::BORDER);
    glass_push_surface(12, 60, 248, 246, 20, Col::SURF_1);
    const int cx = 136, cy = 183, rad = 96;
    draw_aa_circle_outline(cx, cy, rad, Col::BORDER_HI, 180);
    draw_aa_circle_outline(cx, cy, (rad * 2) / 3, Col::BORDER, 140);
    draw_aa_circle_outline(cx, cy, rad / 3, Col::BORDER, 110);
    gfx_draw_line(cx - rad, cy, cx + rad, cy, Col::HAIRLINE);
    gfx_draw_line(cx, cy - rad, cx, cy + rad, Col::HAIRLINE);
    gfx_draw_text_raw(cx, cy - rad - 16, "N", UF_XS, Col::TXT_PRI, UA_CENTER);
    gfx_draw_text_raw(cx, cy + rad + 4, "S", UF_XS, Col::TXT_DIM, UA_CENTER);
    gfx_draw_text_raw(cx + rad + 6, cy - 6, "E", UF_XS, Col::TXT_DIM, UA_LEFT);
    gfx_draw_text_raw(cx - rad - 14, cy - 6, "W", UF_XS, Col::TXT_DIM, UA_LEFT);
    fill_circle_blend(cx, cy, 4, Col::EMERALD, 255);

    for (int i = 0; i < st.naircraft; i++) {
        const Aircraft &a = st.aircraft[i];
        float d = a.dist > 50.0f ? 50.0f : a.dist;
        float pr = (d / 50.0f) * (float)(rad - 8);
        float br = (float)a.bearing * 0.01745329f;
        int ax = cx + (int)lroundf(sinf(br) * pr);
        int ay = cy - (int)lroundf(cosf(br) * pr);
        bool sel = (i == loc.radar_sel);
        uint16_t pc = sel ? Col::AMBER : Col::ACCENT;
        if (sel) fill_circle_blend(ax, ay, 10, Col::AMBER, 55);
        float tr = (float)a.track * 0.01745329f;
        draw_aa_line(ax, ay, ax + (int)lroundf(sinf(tr) * 12), ay - (int)lroundf(cosf(tr) * 12), pc);
        fill_circle_blend(ax, ay, sel ? 4 : 3, sel ? Col::WHITE : pc, 255);
    }
    glass_pop_surface();

    // Selected flight card (272,60, 196x176)
    ui_card(272, 60, 196, 176, 20, Col::SURF_1, Col::BORDER);
    glass_push_surface(272, 60, 196, 176, 20, Col::SURF_1);
    if (st.naircraft > 0 && loc.radar_sel < st.naircraft) {
        const Aircraft &a = st.aircraft[loc.radar_sel];
        text_fit(288, 76, 164, a.callsign, UF_LG, Col::TXT_PRI, UA_LEFT);
        char rt[24];
        if (a.origin[0] || a.dest[0]) snprintf(rt, sizeof(rt), "%s - %s", a.origin, a.dest);
        else snprintf(rt, sizeof(rt), "%s", a.typ);
        ui_badge(288, 112, 120, 24, Col::AMBER_BG, Col::AMBER, rt, UF_XS);
        char m1[32], m2[32], m3[32];
        snprintf(m1, sizeof(m1), "Alt  %ld ft", (long)a.alt);
        snprintf(m2, sizeof(m2), "Spd %d kt | Hdg %d", (int)a.spd, (int)a.track);
        snprintf(m3, sizeof(m3), "%.1f km | SQ %s", a.dist, a.squawk);
        text_fit(288, 148, 164, m1, UF_SM, Col::TXT_PRI, UA_LEFT);
        text_fit(288, 174, 164, m2, UF_XS, Col::TXT_SEC, UA_LEFT);
        text_fit(288, 198, 164, m3, UF_XS, Col::TXT_DIM, UA_LEFT);
    } else {
        gfx_draw_text_raw(370, 140, st.radar_valid ? "No traffic" : "Waiting...", UF_MD, Col::TXT_DIM, UA_CENTER);
    }
    glass_pop_surface();

    // Two HUGE Prev / Next buttons (93x58 each!)
    bool multi = (st.naircraft > 1);
    ui_pill(272, 248, 93, 58, multi ? Col::SURF_2 : Col::SURF_1,
            multi ? Col::TXT_PRI : Col::TXT_DIM, nullptr, UF_SM, Col::BORDER_HI);
    glass_push_surface(272, 248, 93, 58, 29, multi ? Col::SURF_2 : Col::SURF_1);
    draw_chevron_left(294, 277, multi ? Col::TXT_PRI : Col::TXT_DIM);
    gfx_draw_text_raw(308, 248 + (58 - gfx_text_height(UF_SM)) / 2, "Prev", UF_SM,
                      multi ? Col::TXT_PRI : Col::TXT_DIM, UA_LEFT);
    glass_pop_surface();

    ui_pill(375, 248, 93, 58, multi ? Col::SURF_2 : Col::SURF_1,
            multi ? Col::TXT_PRI : Col::TXT_DIM, nullptr, UF_SM, Col::BORDER_HI);
    glass_push_surface(375, 248, 93, 58, 29, multi ? Col::SURF_2 : Col::SURF_1);
    gfx_draw_text_raw(394, 248 + (58 - gfx_text_height(UF_SM)) / 2, "Next", UF_SM,
                      multi ? Col::TXT_PRI : Col::TXT_DIM, UA_LEFT);
    draw_chevron_right(446, 277, multi ? Col::TXT_PRI : Col::TXT_DIM);
    glass_pop_surface();
}

// ========================================================================= WEATHER
static void draw_weather(const AppState &st, const UiLocal &loc) {
    draw_header(back_label(loc), 92, st.place[0] ? st.place : "Weather", "Refresh", 104);

    ui_card(12, 60, 214, 246, 20, Col::SURF_1, Col::BORDER);
    glass_push_surface(12, 60, 214, 246, 20, Col::SURF_1);
    if (st.has_weather) {
        draw_weather_icon(64, 114, 68, st.cond, st.is_day != 0);
        char tbuf[16]; snprintf(tbuf, sizeof(tbuf), "%d", (int)st.temp);
        gfx_draw_text_raw(114, 78, tbuf, UF_XL, Col::TXT_PRI, UA_LEFT);
        draw_degree(120 + gfx_text_width(tbuf, UF_XL), 90, 5, Col::TXT_SEC);
        text_fit(26, 158, 186, st.desc, UF_MD, Col::TXT_PRI, UA_LEFT);
        char fl[32]; snprintf(fl, sizeof(fl), "Feels %d  |  UV %d", (int)st.feels, (int)st.uv_idx);
        gfx_draw_text_raw(26, 190, fl, UF_SM, Col::TXT_SEC, UA_LEFT);
        char hm[40]; snprintf(hm, sizeof(hm), "Hum %d%%  |  Wind %d %s", (int)st.hum, (int)st.wind, st.wind_unit);
        text_fit(26, 216, 186, hm, UF_XS, Col::TXT_SEC, UA_LEFT);
        char sun[40]; snprintf(sun, sizeof(sun), "Rise %s  |  Set %s", st.sunrise, st.sunset);
        text_fit(26, 240, 186, sun, UF_XS, Col::TXT_DIM, UA_LEFT);
        if (st.has_air) {
            char aq[40]; snprintf(aq, sizeof(aq), "PM2.5  %d   %s", (int)st.pm25, st.air_desc);
            ui_badge(26, 266, 178, 26, Col::SURF_2, Col::TXT_PRI, aq, UF_XS);
        }
    } else {
        gfx_draw_text_raw(119, 174, "No data", UF_MD, Col::TXT_DIM, UA_CENTER);
    }
    glass_pop_surface();

    ui_card(236, 60, 232, 246, 20, Col::SURF_1, Col::BORDER);
    glass_push_surface(236, 60, 232, 246, 20, Col::SURF_1);
    int g_lo = 99, g_hi = -99;
    for (int i = 0; i < st.ndays; i++) {
        if (st.days[i].lo < g_lo) g_lo = st.days[i].lo;
        if (st.days[i].hi > g_hi) g_hi = st.days[i].hi;
    }
    for (int i = 0; i < st.ndays && i < 4; i++) {
        const DayForecast &d = st.days[i];
        int ry = 72 + i * 57;
        if (i > 0) gfx_fill_rect(252, ry - 4, 200, 1, Col::HAIRLINE);
        gfx_draw_text_raw(252, ry + 14, d.label, UF_SM, Col::TXT_PRI, UA_LEFT);
        draw_weather_icon(300, ry + 24, 28, d.cond, true);
        char lo[12], hi[12], rn[12];
        snprintf(lo, sizeof(lo), "%d", (int)d.lo);
        snprintf(hi, sizeof(hi), "%d", (int)d.hi);
        snprintf(rn, sizeof(rn), "%d%%", (int)d.rain);
        gfx_draw_text_raw(324, ry + 16, lo, UF_SM, Col::TXT_SEC, UA_LEFT);
        int span = g_hi > g_lo ? (g_hi - g_lo) : 1;
        int pct = ((d.hi - d.lo) * 100) / span;
        glass_bar(350, ry + 22, 34, 6, pct < 25 ? 25 : pct, Col::WHITE);
        gfx_draw_text_raw(392, ry + 16, hi, UF_SM, Col::TXT_PRI, UA_LEFT);
        gfx_draw_text_raw(456, ry + 17, rn, UF_XS, Col::SKY, UA_RIGHT);
    }
    glass_pop_surface();
}

// ========================================================================= MUSIC (Full-canvas!)
static void draw_music(const AppState &st, const UiLocal &loc) {
    draw_header(back_label(loc), 92, st.m_app[0] ? st.m_app : "Media",
                st.spk_muted ? "Muted" : "Mute", 98,
                st.spk_muted ? Col::CORAL_BG : Col::SURF_2,
                st.spk_muted ? Col::CORAL : Col::TXT_PRI,
                st.spk_muted ? Col::CORAL : Col::BORDER_HI);

    if (g_album_art_ready) {
        draw_rounded_bitmap_rgb565(14, 62, 136, 136, 18, g_album_art, ART_SIZE);
    } else {
        ui_card(14, 62, 136, 136, 18, Col::SURF_1, Col::BORDER);
        draw_nav_icon(82, 130, 2, Col::TXT_DIM);
    }

    bool playing = (strcmp(st.m_state, "playing") == 0);
    text_fit(168, 62, 298, st.m_title[0] ? st.m_title : "Nothing playing", UF_LG, Col::TXT_PRI, UA_LEFT);
    text_fit(168, 98, 298, st.m_artist[0] ? st.m_artist : "--", UF_MD, Col::TXT_SEC, UA_LEFT);

    int pos = st.m_pos;
    if (playing && loc.now_ms > st.m_pos_sample_ms) pos += (int)((loc.now_ms - st.m_pos_sample_ms) / 1000u);
    if (st.m_dur > 0 && pos > st.m_dur) pos = st.m_dur;
    int pct = (st.m_dur > 0) ? (pos * 100 / st.m_dur) : 0;
    glass_bar(168, 144, 298, 8, pct, Col::WHITE);
    int skx = 168 + (298 * pct) / 100;
    if (skx < 174) skx = 174;
    if (skx > 460) skx = 460;
    fill_circle_blend(skx, 148, 7, Col::WHITE, 255);
    char p0[12], p1[12]; fmt_mmss(p0, sizeof(p0), pos); fmt_mmss(p1, sizeof(p1), st.m_dur);
    gfx_draw_text_raw(168, 158, p0, UF_XS, Col::TXT_SEC, UA_LEFT);
    gfx_draw_text_raw(466, 158, p1, UF_XS, Col::TXT_DIM, UA_RIGHT);

    // Three HUGE transport controls (y=184, h=58) — hold Prev/Next to rewind/FF 10s
    ui_card(168, 184, 88, 58, 29, Col::SURF_2, Col::BORDER_HI);
    draw_media_glyph(212, 213, 0, Col::TXT_PRI);
    ui_card(266, 180, 102, 64, 32, Col::WHITE, 0);
    draw_media_glyph(317, 212, playing ? 2 : 1, Col::DARK_INK);
    ui_card(378, 184, 88, 58, 29, Col::SURF_2, Col::BORDER_HI);
    draw_media_glyph(422, 213, 3, Col::TXT_PRI);

    // Spacious bottom volume control strip (y=256, h=50) — drag bar or hold -/+
    ui_card(14, 256, 452, 50, 25, Col::SURF_1, Col::BORDER);
    glass_push_surface(14, 256, 452, 50, 25, Col::SURF_1);
    ui_pill(22, 261, 60, 40, Col::SURF_2, Col::TXT_PRI, "-", UF_MD, Col::BORDER_HI);
    uint16_t vcol = st.spk_muted ? Col::TXT_DIM : Col::ACCENT;
    glass_bar(96, 277, 244, 8, st.m_vol, vcol);
    int vkx = 96 + (244 * st.m_vol) / 100;
    if (vkx < 102) vkx = 102;
    if (vkx > 334) vkx = 334;
    fill_circle_blend(vkx, 281, 7, st.spk_muted ? Col::TXT_SEC : Col::WHITE, 255);
    char vb[12]; snprintf(vb, sizeof(vb), "%d%%", (int)st.m_vol);
    gfx_draw_text_raw(372, 271, vb, UF_SM, st.spk_muted ? Col::TXT_DIM : Col::TXT_SEC, UA_CENTER);
    ui_pill(398, 261, 60, 40, Col::SURF_2, Col::TXT_PRI, "+", UF_MD, Col::BORDER_HI);
    glass_pop_surface();
}

// ========================================================================= PC LIVE & DECK
static void draw_pc_live_cards(const AppState &st) {
    // GPU Card (12,60, 224x154)
    ui_card(12, 60, 224, 154, 18, Col::SURF_1, Col::BORDER);
    glass_push_surface(12, 60, 224, 154, 18, Col::SURF_1);
    text_fit(26, 72, 196, st.gpu_name[0] ? st.gpu_name : "GPU", UF_XS, Col::TXT_DIM, UA_LEFT);
    if (st.has_pc) {
        uint16_t gc = st.gpu_temp >= 82 ? Col::CORAL : (st.gpu_temp >= 72 ? Col::AMBER : Col::WHITE);
        glass_arc_gauge(68, 140, 40, 8, st.gpu_load, gc);
        char gl[12]; snprintf(gl, sizeof(gl), "%d%%", (int)st.gpu_load);
        gfx_draw_text_raw(68, 130, gl, UF_SM, Col::TXT_PRI, UA_CENTER);
        char gt[16]; snprintf(gt, sizeof(gt), "%d", (int)st.gpu_temp);
        gfx_draw_text_raw(122, 98, gt, UF_LG, Col::TXT_PRI, UA_LEFT);
        draw_degree(126 + gfx_text_width(gt, UF_LG), 104, 4, Col::TXT_SEC);
        int vpct = st.gpu_mem_total > 0.1f ? (int)(st.gpu_mem_used * 100.0f / st.gpu_mem_total) : 0;
        char vm[28]; snprintf(vm, sizeof(vm), "VRAM %.1f/%.0fG", st.gpu_mem_used, st.gpu_mem_total);
        text_fit(122, 134, 102, vm, UF_XS, Col::TXT_SEC, UA_LEFT);
        glass_bar(122, 152, 98, 6, vpct, Col::ACCENT);
        char gs[32]; snprintf(gs, sizeof(gs), "%dW | %dMHz", (int)st.gpu_power, (int)st.gpu_clock);
        text_fit(122, 174, 102, gs, UF_XS, Col::TXT_DIM, UA_LEFT);
    } else {
        gfx_draw_text_raw(124, 134, "Offline", UF_MD, Col::TXT_DIM, UA_CENTER);
    }
    glass_pop_surface();

    // CPU Card (244,60, 224x154)
    ui_card(244, 60, 224, 154, 18, Col::SURF_1, Col::BORDER);
    glass_push_surface(244, 60, 224, 154, 18, Col::SURF_1);
    text_fit(258, 72, 196, st.cpu_name[0] ? st.cpu_name : "CPU", UF_XS, Col::TXT_DIM, UA_LEFT);
    if (st.has_pc) {
        uint16_t cc = st.cpu_temp >= 85 ? Col::CORAL : (st.cpu_temp >= 75 ? Col::AMBER : Col::ACCENT);
        glass_arc_gauge(300, 140, 40, 8, st.cpu_load, cc);
        char cl[12]; snprintf(cl, sizeof(cl), "%d%%", (int)st.cpu_load);
        gfx_draw_text_raw(300, 130, cl, UF_SM, Col::TXT_PRI, UA_CENTER);
        char ct[16];
        if (st.cpu_temp > 0) {
            snprintf(ct, sizeof(ct), "%d", (int)st.cpu_temp);
            gfx_draw_text_raw(354, 98, ct, UF_LG, Col::TXT_PRI, UA_LEFT);
            draw_degree(358 + gfx_text_width(ct, UF_LG), 104, 4, Col::TXT_SEC);
        } else {
            gfx_draw_text_raw(354, 98, "--", UF_LG, Col::TXT_DIM, UA_LEFT);
        }
        char core[24]; snprintf(core, sizeof(core), "%dC / %dT", (int)st.cpu_cores, (int)st.cpu_threads);
        gfx_draw_text_raw(354, 134, core, UF_XS, Col::TXT_SEC, UA_LEFT);
        char net[28]; snprintf(net, sizeof(net), "RX %.1f TX %.1f", st.net_rx_mbps, st.net_tx_mbps);
        text_fit(354, 156, 102, net, UF_XS, Col::TXT_SEC, UA_LEFT);
        text_fit(354, 178, 102, st.top_proc[0] ? st.top_proc : "Idle", UF_XS, Col::TXT_DIM, UA_LEFT);
    } else {
        gfx_draw_text_raw(356, 134, "Offline", UF_MD, Col::TXT_DIM, UA_CENTER);
    }
    glass_pop_surface();

    // Bottom unified strip (12,224, 456x82)
    ui_card(12, 224, 456, 82, 18, Col::SURF_1, Col::BORDER);
    glass_push_surface(12, 224, 456, 82, 18, Col::SURF_1);
    char rlbl[28]; snprintf(rlbl, sizeof(rlbl), "RAM %.1f/%.0fG", st.ram_used, st.ram_total);
    gfx_draw_text_raw(28, 236, rlbl, UF_XS, Col::TXT_SEC, UA_LEFT);
    glass_bar(28, 254, 130, 6, st.ram_pct, Col::WHITE);
    char dlbl[24]; snprintf(dlbl, sizeof(dlbl), "Disk %d%%", (int)st.disk_pct);
    gfx_draw_text_raw(174, 236, dlbl, UF_XS, Col::TXT_SEC, UA_LEFT);
    glass_bar(174, 254, 130, 6, st.disk_pct, Col::ACCENT);
    char blbl[28]; snprintf(blbl, sizeof(blbl), "Bat %d%%%s", (int)st.battery, st.ac ? " AC" : "");
    gfx_draw_text_raw(322, 236, blbl, UF_XS, Col::TXT_SEC, UA_LEFT);
    glass_bar(322, 254, 130, 6, st.battery, st.ac ? Col::EMERALD : Col::AMBER);

    char f1[20], f2[24], f3[24], f4[24];
    snprintf(f1, sizeof(f1), "%d FPS", (int)st.fps);
    snprintf(f2, sizeof(f2), "1%%L %d", (int)st.fps_low);
    snprintf(f3, sizeof(f3), "Lat %.0fms", st.latency);
    snprintf(f4, sizeof(f4), "Up %s", st.uptime[0] ? st.uptime : "--");
    gfx_draw_text_raw(28, 274, f1, UF_SM, Col::TXT_PRI, UA_LEFT);
    gfx_draw_text_raw(136, 274, f2, UF_SM, Col::TXT_SEC, UA_LEFT);
    gfx_draw_text_raw(248, 274, f3, UF_SM, Col::TXT_SEC, UA_LEFT);
    gfx_draw_text_raw(452, 274, f4, UF_SM, Col::TXT_DIM, UA_RIGHT);
    glass_pop_surface();
}

static void draw_pc(const AppState &st, const UiLocal &loc) {
    if (loc.pc_deck_mode == 0) {
        draw_header(back_label(loc), 92, "PC", "Deck", 118, Col::SURF_2, Col::TXT_PRI, Col::BORDER_HI);
        draw_pc_live_cards(st);
    } else {
        draw_header(back_label(loc), 92, "PC Deck", "Stats", 104, Col::SURF_2, Col::TXT_PRI, Col::BORDER_HI);
        // 8 HUGE 108x76 rounded-rect action tiles (crisp r=18, matches Apps grid)
        struct DeckBtn { int x, y; uint16_t fill, fg, bdr; const char *lbl; };
        const DeckBtn btns[8] = {
            {12,  62,  st.mic_muted ? Col::CORAL_BG : Col::SURF_1, st.mic_muted ? Col::CORAL : Col::TXT_PRI, st.mic_muted ? Col::CORAL : Col::BORDER_HI, st.mic_muted ? "Mic Off" : "Mic On"},
            {128, 62,  st.spk_muted ? Col::CORAL_BG : Col::SURF_1, st.spk_muted ? Col::CORAL : Col::TXT_PRI, st.spk_muted ? Col::CORAL : Col::BORDER_HI, st.spk_muted ? "Spk Off" : "Spk On"},
            {244, 62,  Col::SURF_1, Col::TXT_PRI, Col::BORDER_HI, "Lock PC"},
            {360, 62,  Col::SURF_1, Col::TXT_PRI, Col::BORDER_HI, "Sleep"},
            {12,  148, Col::SURF_1, Col::TXT_PRI, Col::BORDER_HI, "Focus"},
            {128, 148, Col::SURF_1, Col::TXT_PRI, Col::BORDER_HI, "Pin Clip"},
            {244, 148, Col::CORAL_BG, Col::CORAL, Col::CORAL, "Power"},
            {360, 148, Col::SURF_1, Col::TXT_PRI, Col::BORDER_HI, "Audio Out"},
        };
        int th = gfx_text_height(UF_SM);
        for (int i = 0; i < 8; i++) {
            const DeckBtn &b = btns[i];
            ui_card(b.x, b.y, 108, 76, 18, b.fill, b.bdr);
            glass_push_surface(b.x, b.y, 108, 76, 18, b.fill);
            text_fit(b.x + 54, b.y + (76 - th) / 2, 92, b.lbl, UF_SM, b.fg, UA_CENTER);
            glass_pop_surface();
        }

        // Fat tactile PC Brightness bar (y=236, h=70)
        ui_card(12, 236, 456, 70, 20, Col::SURF_1, Col::BORDER);
        glass_push_surface(12, 236, 456, 70, 20, Col::SURF_1);
        ui_pill(22, 246, 68, 50, Col::SURF_2, Col::TXT_PRI, "-", UF_MD, Col::BORDER_HI);
        char brt[28];
        if (st.pc_bright >= 0) snprintf(brt, sizeof(brt), "Display  %d%%", (int)st.pc_bright);
        else snprintf(brt, sizeof(brt), "Display  --");
        gfx_draw_text_raw(240, 246, brt, UF_XS, Col::TXT_SEC, UA_CENTER);
        int bp = st.pc_bright >= 0 ? st.pc_bright : 0;
        glass_bar(106, 272, 268, 10, bp, Col::WHITE);
        int bkx = 106 + (268 * bp) / 100;
        if (bkx < 113) bkx = 113;
        if (bkx > 367) bkx = 367;
        fill_circle_blend(bkx, 277, 8, Col::WHITE, 255);
        ui_pill(390, 246, 68, 50, Col::SURF_2, Col::TXT_PRI, "+", UF_MD, Col::BORDER_HI);
        glass_pop_surface();
    }
}

// ========================================================================= COMMS
static void draw_comms(const AppState &st, const UiLocal &loc) {
    draw_header(back_label(loc), 92, "Comms",
                loc.comms_tab == 2 ? "Clear All" : nullptr, 114,
                Col::CORAL_BG, Col::CORAL, Col::CORAL);

    // 3 generous 146x42 tabs
    ui_pill(12,  58, 146, 42, loc.comms_tab == 0 ? Col::WHITE : Col::SURF_1,
            loc.comms_tab == 0 ? Col::DARK_INK : Col::TXT_SEC, "Meets", UF_SM,
            loc.comms_tab == 0 ? 0 : Col::BORDER);
    ui_pill(167, 58, 146, 42, loc.comms_tab == 1 ? Col::WHITE : Col::SURF_1,
            loc.comms_tab == 1 ? Col::DARK_INK : Col::TXT_SEC, "Tasks", UF_SM,
            loc.comms_tab == 1 ? 0 : Col::BORDER);
    char nlbl[20]; snprintf(nlbl, sizeof(nlbl), "Alerts (%d)", (int)st.nnotifs);
    ui_pill(322, 58, 146, 42, loc.comms_tab == 2 ? Col::WHITE : Col::SURF_1,
            loc.comms_tab == 2 ? Col::DARK_INK : Col::TXT_SEC, nlbl, UF_SM,
            loc.comms_tab == 2 ? 0 : Col::BORDER);

    ui_card(12, 110, 456, 196, 18, Col::SURF_1, Col::BORDER);
    glass_push_surface(12, 110, 456, 196, 18, Col::SURF_1);
    if (loc.comms_tab == 0) {
        if (st.nmeets == 0) gfx_draw_text_raw(240, 200, "No meetings", UF_MD, Col::TXT_DIM, UA_CENTER);
        else for (int i = 0; i < st.nmeets && i < 4; i++) {
            int ry = 122 + i * 44;
            if (i > 0) gfx_fill_rect(28, ry - 4, 424, 1, Col::HAIRLINE);
            gfx_draw_text_raw(28, ry + 8, st.meets[i].time, UF_SM, Col::TXT_SEC, UA_LEFT);
            text_fit(88, ry + 8, 290, st.meets[i].title, UF_SM, Col::TXT_PRI, UA_LEFT);
            if (st.meets[i].online) ui_badge(394, ry + 5, 58, 24, Col::EMERALD_BG, Col::EMERALD, "Live", UF_XS);
        }
    } else if (loc.comms_tab == 1) {
        if (st.ntasks == 0) gfx_draw_text_raw(240, 200, "No tasks", UF_MD, Col::TXT_DIM, UA_CENTER);
        else for (int i = 0; i < st.ntasks && i < 4; i++) {
            int ry = 122 + i * 44;
            if (i > 0) gfx_fill_rect(28, ry - 4, 424, 1, Col::HAIRLINE);
            ui_badge(28, ry + 6, 62, 24, Col::SURF_2, Col::TXT_SEC, st.tasks[i].kind, UF_XS);
            text_fit(102, ry + 8, 268, st.tasks[i].title, UF_SM, Col::TXT_PRI, UA_LEFT);
            text_fit(452, ry + 9, 78, st.tasks[i].due, UF_XS, Col::TXT_DIM, UA_RIGHT);
        }
    } else {
        if (st.nnotifs == 0) gfx_draw_text_raw(240, 200, "No alerts", UF_MD, Col::TXT_DIM, UA_CENTER);
        else for (int i = 0; i < st.nnotifs && i < 3; i++) {
            int ry = 120 + i * 60;
            if (i > 0) gfx_fill_rect(28, ry - 4, 424, 1, Col::HAIRLINE);
            text_fit(28, ry + 4, 344, st.notifs[i].title, UF_SM, Col::TXT_PRI, UA_LEFT);
            text_fit(28, ry + 26, 344, st.notifs[i].body, UF_XS, Col::TXT_DIM, UA_LEFT);
            ui_pill(388, ry + 4, 66, 42, Col::SURF_2, Col::CORAL, "Clear", UF_XS, Col::BORDER_HI);
        }
    }
    glass_pop_surface();
}

// ========================================================================= TIMER
static void draw_timer(const AppState &st, const UiLocal &loc) {
    draw_header(back_label(loc), 92, "Timer");

    ui_card(12, 60, 456, 246, 20, Col::SURF_1, Col::BORDER);
    glass_push_surface(12, 60, 456, 246, 20, Col::SURF_1);
    int pct = (st.timer_preset > 0) ? (st.timer_left * 100 / st.timer_preset) : 0;
    uint16_t rc = st.timer_done_alert ? Col::EMERALD : (st.timer_running ? Col::WHITE : Col::TXT_SEC);
    glass_arc_gauge(128, 183, 86, 11, pct, rc);
    char tb[16]; fmt_mmss(tb, sizeof(tb), st.timer_left);
    gfx_draw_text_raw(128, 160, tb, UF_LG, Col::TXT_PRI, UA_CENTER);
    gfx_draw_text_raw(128, 198, st.timer_done_alert ? "Done" : (st.timer_running ? "Running" : "Ready"),
                      UF_SM, rc, UA_CENTER);

    static const int kPre[4] = {5, 15, 25, 45};
    for (int i = 0; i < 4; i++) {
        char pl[12]; snprintf(pl, sizeof(pl), "%d min", kPre[i]);
        bool act = (st.timer_preset == kPre[i] * 60);
        ui_pill(242 + (i % 2) * 110, 74 + (i / 2) * 56, 102, 48,
                act ? Col::WHITE : Col::SURF_2,
                act ? Col::DARK_INK : Col::TXT_PRI, pl, UF_SM, act ? 0 : Col::BORDER_HI);
    }

    ui_pill(242, 190, 212, 54, st.timer_running ? Col::SURF_3 : Col::EMERALD,
            st.timer_running ? Col::WHITE : Col::DARK_INK,
            st.timer_running ? "Pause" : "Start", UF_MD, st.timer_running ? Col::BORDER_HI : 0);
    ui_pill(242, 252, 212, 44, Col::SURF_2, Col::TXT_SEC, "Reset", UF_SM, Col::BORDER);
    glass_pop_surface();
}

// ========================================================================= CLIPBOARD + QR
static void draw_clip(const AppState &st, const UiLocal &loc) {
    draw_header(back_label(loc), 92, "Clipboard", "Refresh", 104);
    ui_card(12, 60, 244, 246, 18, Col::SURF_1, Col::BORDER);
    glass_push_surface(12, 60, 244, 246, 18, Col::SURF_1);
    if (st.nclip == 0) {
        gfx_draw_text_raw(134, 174, "Empty", UF_MD, Col::TXT_DIM, UA_CENTER);
    } else {
        for (int i = 0; i < st.nclip && i < MAX_CLIPS; i++) {
            int ry = 70 + i * 58;
            bool sel = (i == st.sel_clip);
            ui_card(20, ry, 228, 52, 12, sel ? Col::SURF_3 : Col::SURF_2, sel ? Col::BORDER_HI : 0);
            glass_push_surface(20, ry, 228, 52, 12, sel ? Col::SURF_3 : Col::SURF_2);
            text_wrap(32, ry + 10, 204, 2, 16, st.clips[i], UF_XS, sel ? Col::WHITE : Col::TXT_PRI);
            glass_pop_surface();
        }
    }
    glass_pop_surface();

    ui_card(268, 60, 200, 246, 18, Col::SURF_1, Col::BORDER);
    if (st.nclip > 0 && st.sel_clip < st.nclip) {
        static uint8_t qr[33 * 33];
        int qsz = qr_encode_strict(st.clips[st.sel_clip], qr);
        if (qsz > 0) {
            int scale = 158 / qsz;
            if (scale < 2) scale = 2;
            int px_sz = qsz * scale;
            int pad = 10;
            int qx = 368 - (px_sz + pad * 2) / 2;
            int qy = 170 - (px_sz + pad * 2) / 2;
            gfx_fill_rect(qx, qy, px_sz + pad * 2, px_sz + pad * 2, Col::WHITE);
            for (int r = 0; r < qsz; r++) {
                for (int c = 0; c < qsz; c++) {
                    if (qr[r * qsz + c]) {
                        gfx_fill_rect(qx + pad + c * scale, qy + pad + r * scale, scale, scale, Col::DARK_INK);
                    }
                }
            }
            char len_s[24]; snprintf(len_s, sizeof(len_s), "%d chars", (int)strlen(st.clips[st.sel_clip]));
            glass_push_surface(268, 60, 200, 246, 18, Col::SURF_1);
            gfx_draw_text_raw(368, 276, len_s, UF_XS, Col::TXT_DIM, UA_CENTER);
            glass_pop_surface();
        } else {
            glass_push_surface(268, 60, 200, 246, 18, Col::SURF_1);
            gfx_draw_text_raw(368, 166, "Too long", UF_MD, Col::CORAL, UA_CENTER);
            gfx_draw_text_raw(368, 194, "Max 78 bytes", UF_XS, Col::TXT_SEC, UA_CENTER);
            glass_pop_surface();
        }
    } else {
        glass_push_surface(268, 60, 200, 246, 18, Col::SURF_1);
        gfx_draw_text_raw(368, 174, "No QR", UF_MD, Col::TXT_DIM, UA_CENTER);
        glass_pop_surface();
    }
}

// ========================================================================= PINNED
static void draw_pin(const AppState &st, const UiLocal &loc) {
    draw_header(back_label(loc), 92, "Pinned", "Grab Clip", 116);
    ui_card(12, 60, 456, 246, 18, Col::SURF_1, Col::BORDER);
    glass_push_surface(12, 60, 456, 246, 18, Col::SURF_1);
    if (!st.have_pin) {
        gfx_draw_text_raw(240, 174, "Nothing pinned", UF_MD, Col::TXT_DIM, UA_CENTER);
    } else if (st.pin_is_img && g_pin_thumb_ready) {
        draw_pin_1bpp_scaled(44, 72, 392, 222, g_pin_thumb, PIN_THUMB_W, PIN_THUMB_H);
    } else {
        text_wrap(30, 82, 420, 8, 25, st.pin_note, UF_MD, Col::TXT_PRI);
    }
    glass_pop_surface();
}

// ========================================================================= SETTINGS
static void draw_settings(const AppState &st, const UiLocal &loc) {
    draw_header(back_label(loc), 92, "Settings", "Reboot", 104, Col::CORAL_BG, Col::CORAL, Col::CORAL);

    // Brightness card (12,60, 456x68)
    ui_card(12, 60, 456, 68, 18, Col::SURF_1, Col::BORDER);
    glass_push_surface(12, 60, 456, 68, 18, Col::SURF_1);
    ui_pill(22, 69, 64, 50, Col::SURF_2, Col::TXT_PRI, "-", UF_MD, Col::BORDER_HI);
    char bl[28]; snprintf(bl, sizeof(bl), "Brightness  %d%%", (int)loc.brightness);
    gfx_draw_text_raw(240, 69, bl, UF_XS, Col::TXT_SEC, UA_CENTER);
    glass_bar(102, 95, 276, 10, loc.brightness, Col::WHITE);
    int skx = 102 + (276 * loc.brightness) / 100;
    if (skx < 109) skx = 109;
    if (skx > 371) skx = 371;
    fill_circle_blend(skx, 100, 8, Col::WHITE, 255);
    ui_pill(394, 69, 64, 50, Col::SURF_2, Col::TXT_PRI, "+", UF_MD, Col::BORDER_HI);
    glass_pop_surface();

    // 3 generous 144x56 action pills
    ui_pill(12,  138, 144, 56, Col::SURF_1, Col::TXT_PRI, "AP Setup", UF_SM, Col::BORDER_HI);
    ui_pill(168, 138, 144, 56, Col::SURF_1, Col::TXT_PRI, "Recalibrate", UF_SM, Col::BORDER_HI);
    ui_pill(324, 138, 144, 56, Col::SURF_1, Col::TXT_PRI, "Sync Now", UF_SM, Col::BORDER_HI);

    // Diagnostics card (12,206, 456x100)
    ui_card(12, 206, 456, 100, 18, Col::SURF_1, Col::BORDER);
    glass_push_surface(12, 206, 456, 100, 18, Col::SURF_1);
    char l1[48], l2[48], l3[48], l4[48];
    snprintf(l1, sizeof(l1), "Link  %s", st.ip_str[0] ? st.ip_str : "--");
    snprintf(l2, sizeof(l2), "RSSI  %d dBm", (int)st.wifi_rssi);
    snprintf(l3, sizeof(l3), "Heap  %lu KB  (max %lu KB)",
             (unsigned long)(loc.free_heap / 1024u), (unsigned long)(loc.largest_block / 1024u));
    snprintf(l4, sizeof(l4), "FW %s  |  Up %lus  |  Crash %lu",
             CYD_FW_VERSION, (unsigned long)loc.uptime_s, (unsigned long)loc.crash_count);
    gfx_draw_text_raw(28, 222, l1, UF_SM, Col::TXT_PRI, UA_LEFT);
    gfx_draw_text_raw(270, 222, l2, UF_SM, Col::TXT_SEC, UA_LEFT);
    gfx_draw_text_raw(28, 248, l3, UF_SM, Col::TXT_SEC, UA_LEFT);
    gfx_draw_text_raw(28, 274, l4, UF_XS, Col::TXT_DIM, UA_LEFT);
    glass_pop_surface();
}

// ========================================================================= STANDBY / PORTAL / CALIBRATE
static void draw_standby(const AppState &st) {
    draw_backdrop_rect(0, 0, DISPLAY_W, DISPLAY_H);
    const char *clk = st.clock_s[0] ? st.clock_s : "--:--";
    gfx_draw_text_raw(240, 74, clk, UF_XL, Col::TXT_PRI, UA_CENTER);
    text_fit(240, 152, 340, st.date_s[0] ? st.date_s : "PC Locked", UF_MD, Col::TXT_SEC, UA_CENTER);
    if (st.has_weather) {
        draw_weather_icon(176, 212, 42, st.cond, st.is_day != 0);
        char wt[12]; snprintf(wt, sizeof(wt), "%d", (int)st.temp);
        gfx_draw_text_raw(208, 200, wt, UF_MD, Col::TXT_SEC, UA_LEFT);
        int tx = 208 + gfx_text_width(wt, UF_MD);
        draw_degree(tx + 4, 204, 3, Col::TXT_SEC);
        char rest[32]; snprintf(rest, sizeof(rest), "|  %s", st.desc);
        text_fit(tx + 14, 200, 196, rest, UF_MD, Col::TXT_SEC, UA_LEFT);
    }
    if (st.ncal > 0) {
        char nx[32]; snprintf(nx, sizeof(nx), "Next: %s", st.cal[0].time);
        gfx_draw_text_raw(240, 260, nx, UF_SM, Col::TXT_DIM, UA_CENTER);
    }
}

static void draw_portal(void) {
    draw_backdrop_rect(0, 0, DISPLAY_W, DISPLAY_H);
    ui_card(42, 36, 396, 248, 24, Col::SURF_1, Col::BORDER);
    glass_push_surface(42, 36, 396, 248, 24, Col::SURF_1);
    gfx_draw_text_raw(240, 66, "Wi-Fi Setup", UF_LG, Col::TXT_PRI, UA_CENTER);
    gfx_draw_text_raw(240, 114, "1. Join network on your phone:", UF_SM, Col::TXT_SEC, UA_CENTER);
    ui_badge(110, 142, 260, 38, Col::SURF_3, Col::WHITE, SETUP_AP_SSID, UF_MD);
    gfx_draw_text_raw(240, 198, "2. Open http://192.168.4.1", UF_MD, Col::TXT_PRI, UA_CENTER);
    gfx_draw_text_raw(240, 242, "Save credentials to reboot", UF_XS, Col::TXT_DIM, UA_CENTER);
    glass_pop_surface();
}

static void draw_calibrate(const UiLocal &loc) {
    draw_backdrop_rect(0, 0, DISPLAY_W, DISPLAY_H);
    gfx_draw_text_raw(240, 18, "Touch Calibration", UF_MD, Col::TXT_PRI, UA_CENTER);
    char msg[40];
    if (loc.cal_error) snprintf(msg, sizeof(msg), "Retry: tap crosshair %d of 5", loc.cal_step + 1);
    else snprintf(msg, sizeof(msg), "Tap crosshair %d of 5", loc.cal_step + 1);
    gfx_draw_text_raw(240, 50, msg, UF_SM, loc.cal_error ? Col::CORAL : Col::TXT_SEC, UA_CENTER);
    static const int kPx[5][2] = {{40, 40}, {440, 40}, {240, 160}, {40, 280}, {440, 280}};
    int idx = loc.cal_step < 5 ? loc.cal_step : 4;
    int tx = kPx[idx][0], ty = kPx[idx][1];
    draw_aa_circle_outline(tx, ty, 20, Col::TXT_SEC, 230);
    draw_aa_circle_outline(tx, ty, 8, Col::WHITE, 255);
    gfx_draw_line(tx - 26, ty, tx + 26, ty, Col::TXT_SEC);
    gfx_draw_line(tx, ty - 26, tx, ty + 26, Col::TXT_SEC);
}

// ========================================================================= OVERLAYS
void ui_render_call_overlay(const AppState &st) {
    glass_reset_surface();
    draw_backdrop_rect(0, 0, DISPLAY_W, DISPLAY_H);
    ui_card(36, 48, 408, 224, 26, Col::SURF_1, Col::BORDER_HI);
    glass_push_surface(36, 48, 408, 224, 26, Col::SURF_1);
    gfx_draw_text_raw(240, 72, st.call_app[0] ? st.call_app : "Incoming Call", UF_SM, Col::TXT_SEC, UA_CENTER);
    text_fit(240, 108, 360, st.call_caller[0] ? st.call_caller : "Unknown", UF_LG, Col::WHITE, UA_CENTER);
    gfx_draw_text_raw(240, 148, st.call_status[0] ? st.call_status : "ringing", UF_SM, Col::TXT_DIM, UA_CENTER);
    ui_pill(56,  188, 114, 62, Col::CORAL,   Col::DARK_INK, "Decline", UF_SM);
    ui_pill(183, 188, 114, 62, Col::SURF_2,  Col::TXT_PRI, st.mic_muted ? "Unmute" : "Mute", UF_SM, Col::BORDER_HI);
    ui_pill(310, 188, 114, 62, Col::EMERALD, Col::DARK_INK, "Accept", UF_SM);
    glass_pop_surface();
}

void ui_render_job_toast(const AppState &st) {
    glass_reset_surface();
    draw_backdrop_rect(116, 268, 248, 42);
    ui_pill(118, 268, 244, 42, Col::EMERALD_BG, Col::EMERALD, st.job_banner, UF_SM, Col::EMERALD);
}

// ========================================================================= PARTIAL DIRTY UPDATES
void ui_redraw_home_clock(const AppState &st) {
    glass_reset_surface();
    draw_home_clock_block(st);
}

void ui_redraw_music_progress(const AppState &st, const UiLocal &loc) {
    bool playing = (strcmp(st.m_state, "playing") == 0);
    int pos = st.m_pos;
    if (playing && loc.now_ms > st.m_pos_sample_ms) pos += (int)((loc.now_ms - st.m_pos_sample_ms) / 1000u);
    if (st.m_dur > 0 && pos > st.m_dur) pos = st.m_dur;
    int pct = (st.m_dur > 0) ? (pos * 100 / st.m_dur) : 0;

    glass_reset_surface();
    draw_backdrop_rect(164, 138, 306, 38);
    glass_bar(168, 144, 298, 8, pct, Col::WHITE);
    int skx = 168 + (298 * pct) / 100;
    if (skx < 174) skx = 174;
    if (skx > 460) skx = 460;
    fill_circle_blend(skx, 148, 7, Col::WHITE, 255);
    char p0[12], p1[12];
    fmt_mmss(p0, sizeof(p0), pos);
    fmt_mmss(p1, sizeof(p1), st.m_dur);
    gfx_draw_text_raw(168, 158, p0, UF_XS, Col::TXT_SEC, UA_LEFT);
    gfx_draw_text_raw(466, 158, p1, UF_XS, Col::TXT_DIM, UA_RIGHT);
}

void ui_redraw_music_volume(const AppState &st) {
    glass_reset_surface();
    glass_push_surface(14, 256, 452, 50, 25, Col::SURF_1);
    gfx_fill_rect(88, 268, 306, 26, Col::SURF_1);
    uint16_t vcol = st.spk_muted ? Col::TXT_DIM : Col::ACCENT;
    glass_bar(96, 277, 244, 8, st.m_vol, vcol);
    int vkx = 96 + (244 * st.m_vol) / 100;
    if (vkx < 102) vkx = 102;
    if (vkx > 334) vkx = 334;
    fill_circle_blend(vkx, 281, 7, st.spk_muted ? Col::TXT_SEC : Col::WHITE, 255);
    char vb[12]; snprintf(vb, sizeof(vb), "%d%%", (int)st.m_vol);
    gfx_draw_text_raw(372, 271, vb, UF_SM, st.spk_muted ? Col::TXT_DIM : Col::TXT_SEC, UA_CENTER);
    glass_pop_surface();
}

void ui_redraw_pc_brightness(const AppState &st) {
    glass_reset_surface();
    glass_push_surface(12, 236, 456, 70, 20, Col::SURF_1);
    gfx_fill_rect(96, 242, 288, 52, Col::SURF_1);
    char brt[28];
    if (st.pc_bright >= 0) snprintf(brt, sizeof(brt), "Display  %d%%", (int)st.pc_bright);
    else snprintf(brt, sizeof(brt), "Display  --");
    gfx_draw_text_raw(240, 246, brt, UF_XS, Col::TXT_SEC, UA_CENTER);
    int bp = st.pc_bright >= 0 ? st.pc_bright : 0;
    glass_bar(106, 272, 268, 10, bp, Col::WHITE);
    int bkx = 106 + (268 * bp) / 100;
    if (bkx < 113) bkx = 113;
    if (bkx > 367) bkx = 367;
    fill_circle_blend(bkx, 277, 8, Col::WHITE, 255);
    glass_pop_surface();
}

void ui_redraw_settings_brightness(uint8_t pct) {
    glass_reset_surface();
    glass_push_surface(12, 60, 456, 68, 18, Col::SURF_1);
    gfx_fill_rect(92, 65, 296, 52, Col::SURF_1);
    char bl[28]; snprintf(bl, sizeof(bl), "Brightness  %d%%", (int)pct);
    gfx_draw_text_raw(240, 69, bl, UF_XS, Col::TXT_SEC, UA_CENTER);
    glass_bar(102, 95, 276, 10, pct, Col::WHITE);
    int skx = 102 + (276 * pct) / 100;
    if (skx < 109) skx = 109;
    if (skx > 371) skx = 371;
    fill_circle_blend(skx, 100, 8, Col::WHITE, 255);
    glass_pop_surface();
}

void ui_animate_page_dots(DeskPage from_page, DeskPage to_page) {
    static const DeskPage kRing[5] = {PAGE_HOME, PAGE_PC, PAGE_MUSIC, PAGE_MARKETS, PAGE_RADAR};
    int fi = -1, ti = -1;
    for (int i = 0; i < 5; i++) {
        if (kRing[i] == from_page) fi = i;
        if (kRing[i] == to_page) ti = i;
    }
    if (fi < 0 || ti < 0 || fi == ti) return;
    int start_x = 240 - 2 * 14;
    int fx = start_x + fi * 14;
    int tx = start_x + ti * 14;
    // 4-step cubic ease-out pill glide along bottom page indicator
    static const uint8_t kEase[4] = {96, 178, 232, 255};
    for (int s = 0; s < 4; s++) {
        draw_backdrop_rect(start_x - 10, 311, 78, 6);
        for (int i = 0; i < 5; i++) {
            int dx = start_x + i * 14;
            gfx_fill_rect(dx - 1, 312, 3, 3, Col::BORDER_HI);
        }
        int px = fx + ((tx - fx) * kEase[s]) / 255;
        gfx_fill_rect(px - 5, 312, 11, 3, Col::TXT_SEC);
#if defined(ESP_PLATFORM) || defined(ARDUINO)
        if (s < 3) {
            gfx_end_bus();
            vTaskDelay(pdMS_TO_TICKS(16));
            gfx_begin_bus();
        }
#endif
    }
}

void ui_redraw_home_music_bar(const AppState &st, const UiLocal &loc) {
    bool playing = (strcmp(st.m_state, "playing") == 0);
    int pos = st.m_pos;
    if (playing && loc.now_ms > st.m_pos_sample_ms) pos += (int)((loc.now_ms - st.m_pos_sample_ms) / 1000u);
    if (st.m_dur > 0 && pos > st.m_dur) pos = st.m_dur;
    int pct = (st.m_dur > 0) ? (pos * 100 / st.m_dur) : 0;
    glass_reset_surface();
    glass_push_surface(246, 14, 220, 144, 20, Col::SURF_1);
    glass_bar(326, 74, 126, 5, pct, Col::WHITE);
    glass_pop_surface();
}

void ui_redraw_timer_ring(const AppState &st) {
    glass_reset_surface();
    glass_push_surface(12, 60, 456, 246, 20, Col::SURF_1);
    int pct = (st.timer_preset > 0) ? (st.timer_left * 100 / st.timer_preset) : 0;
    uint16_t rc = st.timer_done_alert ? Col::EMERALD : (st.timer_running ? Col::WHITE : Col::TXT_SEC);
    glass_arc_gauge(128, 183, 86, 11, pct, rc);
    uint16_t row[132];
    for (int py = 152; py < 224; py++) {
        for (int i = 0; i < 132; i++) row[i] = Col::SURF_1;
        gfx_push_span(62, py, 132, row);
    }
    char tb[16]; fmt_mmss(tb, sizeof(tb), st.timer_left);
    gfx_draw_text_raw(128, 160, tb, UF_LG, Col::TXT_PRI, UA_CENTER);
    gfx_draw_text_raw(128, 198, st.timer_done_alert ? "Done" : (st.timer_running ? "Running" : "Ready"),
                      UF_SM, rc, UA_CENTER);
    glass_pop_surface();
}

void ui_redraw_pc_live_metrics(const AppState &st) {
    glass_reset_surface();
    draw_pc_live_cards(st);
}

// ========================================================================= DISPATCH
// Whisper-quiet 5-dot swipe indicator along bottom edge (zero button height stolen)
static void draw_page_dots(DeskPage page) {
    static const DeskPage kRing[5] = {PAGE_HOME, PAGE_PC, PAGE_MUSIC, PAGE_MARKETS, PAGE_RADAR};
    int cur = -1;
    for (int i = 0; i < 5; i++) if (kRing[i] == page) { cur = i; break; }
    if (cur < 0) return;
    int start_x = 240 - 2 * 14;
    for (int i = 0; i < 5; i++) {
        int dx = start_x + i * 14;
        if (i == cur) gfx_fill_rect(dx - 5, 312, 11, 3, Col::TXT_SEC);
        else gfx_fill_rect(dx - 1, 312, 3, 3, Col::BORDER_HI);
    }
}

void ui_render_page(const AppState &st, const UiLocal &loc, bool clear_bg) {
    glass_reset_surface();
    if (loc.page == PAGE_STANDBY) { draw_standby(st); return; }
    if (loc.page == PAGE_SETUP_PORTAL) { draw_portal(); return; }
    if (loc.page == PAGE_CALIBRATE) { draw_calibrate(loc); return; }

    if (clear_bg) draw_backdrop_rect(0, 0, DISPLAY_W, DISPLAY_H);
    switch (loc.page) {
        case PAGE_HOME:         draw_home(st, loc); break;
        case PAGE_MARKETS:      draw_markets(st, loc); break;
        case PAGE_NEWS_READER:  draw_news_reader(st, loc); break;
        case PAGE_STOCK_DETAIL: draw_stock_detail(st); break;
        case PAGE_RADAR:        draw_radar(st, loc); break;
        case PAGE_WEATHER:      draw_weather(st, loc); break;
        case PAGE_MUSIC:        draw_music(st, loc); break;
        case PAGE_PC:           draw_pc(st, loc); break;
        case PAGE_MORE:         draw_more(st, loc); break;
        case PAGE_COMMS:        draw_comms(st, loc); break;
        case PAGE_TIMER:        draw_timer(st, loc); break;
        case PAGE_CLIP:         draw_clip(st, loc); break;
        case PAGE_PIN:          draw_pin(st, loc); break;
        case PAGE_SETTINGS:     draw_settings(st, loc); break;
        default:                draw_home(st, loc); break;
    }
    if (st.job_banner[0] && strcmp(st.job_banner, loc.dismissed_job) != 0) {
        ui_render_job_toast(st);
    }
    draw_page_dots(loc.page);
    if (st.call_active && (!loc.call_dismissed_local || strcmp(st.call_id, loc.dismissed_call_id) != 0)) {
        ui_render_call_overlay(st);
    }
}

// ========================================================================= SWIPE NAVIGATION
bool ui_handle_swipe(int dir, const AppState &st, UiLocal &loc) {
    static const DeskPage kRing[5] = {PAGE_HOME, PAGE_PC, PAGE_MUSIC, PAGE_MARKETS, PAGE_RADAR};
    int cur = -1;
    for (int i = 0; i < 5; i++) {
        if (loc.page == kRing[i]) { cur = i; break; }
    }
    if (cur < 0) return false;
    int nxt = (cur + (dir > 0 ? 1 : 4)) % 5;
    loc.prev_page = loc.page;
    loc.page = kRing[nxt];
    if (loc.page == PAGE_RADAR) enqueue_cmd(CMD_FETCH_RADAR);
    if (loc.page == PAGE_MARKETS && st.nnews == 0) enqueue_cmd(CMD_NEWS_CAT, st.news_cat);
    return true;
}

// ========================================================================= TOUCH ROUTING (1:1 tight hit-boxes!)
bool ui_handle_tap(int tx, int ty, AppState &st, UiLocal &loc,
                   void (*on_brightness)(uint8_t),
                   void (*on_recalibrate)(void),
                   void (*on_portal)(void),
                   void (*on_reboot)(void)) {
    if (loc.page == PAGE_SETUP_PORTAL || loc.page == PAGE_CALIBRATE) return false;

    if (loc.page == PAGE_STANDBY) {
        loc.standby_wake_until_ms = loc.now_ms + STANDBY_WAKE_HOLD_MS;
        loc.page = loc.prev_page;
        return true;
    }

    if (st.call_active && (!loc.call_dismissed_local || strcmp(st.call_id, loc.dismissed_call_id) != 0)) {
        if (hit(tx, ty, 56, 188, 114, 62)) {
            enqueue_cmd(CMD_CALL_DECLINE, 0, st.call_id);
            loc.call_dismissed_local = true;
            strncpy(loc.dismissed_call_id, st.call_id, sizeof(loc.dismissed_call_id) - 1);
            return true;
        }
        if (hit(tx, ty, 183, 188, 114, 62)) { enqueue_cmd(CMD_CALL_MIC_MUTE); return true; }
        if (hit(tx, ty, 310, 188, 114, 62)) {
            enqueue_cmd(CMD_CALL_ACCEPT, 0, st.call_id);
            loc.call_dismissed_local = true;
            strncpy(loc.dismissed_call_id, st.call_id, sizeof(loc.dismissed_call_id) - 1);
            return true;
        }
        return false;
    }

    if (st.job_banner[0] && strcmp(st.job_banner, loc.dismissed_job) != 0 &&
        hit(tx, ty, 118, 268, 244, 42)) {
        strncpy(loc.dismissed_job, st.job_banner, sizeof(loc.dismissed_job) - 1);
        enqueue_cmd(CMD_DECK_JOB_CLEAR);
        return true;
    }

    switch (loc.page) {
        case PAGE_HOME:
            if (hit(tx, ty, 14, 118, 220, 188)) { loc.prev_page = PAGE_HOME; loc.page = PAGE_WEATHER; return true; }
            if (hit(tx, ty, 246, 14, 220, 144)) {
                bool playing = (strcmp(st.m_state, "playing") == 0 || strcmp(st.m_state, "paused") == 0) && st.m_title[0];
                if (playing && hit(tx, ty, 254, 90, 104, 58)) {
                    bool is_play = (strcmp(st.m_state, "playing") == 0);
                    strncpy(st.m_state, is_play ? "paused" : "playing", sizeof(st.m_state) - 1);
                    hold_flag(g_hold_play_until_ms, loc.now_ms);
                    enqueue_cmd(CMD_MUSIC_PLAYPAUSE);
                    return true;
                }
                if (playing && hit(tx, ty, 358, 90, 104, 58)) { enqueue_cmd(CMD_MUSIC_NEXT); return true; }
                loc.prev_page = PAGE_HOME;
                loc.page = playing ? PAGE_MUSIC : PAGE_PC;
                return true;
            }
            if (hit(tx, ty, 246, 168, 220, 76)) {
                loc.prev_page = PAGE_HOME;
                loc.page = PAGE_MARKETS;
                loc.markets_news_mode = false;
                return true;
            }
            if (hit(tx, ty, 246, 254, 116, 52)) {
                loc.prev_page = PAGE_HOME;
                loc.page = PAGE_COMMS;
                enqueue_cmd(CMD_FETCH_COMMS);
                return true;
            }
            if (hit(tx, ty, 370, 254, 96, 52)) {
                loc.apps_return_page = PAGE_HOME;
                loc.page = PAGE_MORE;
                return true;
            }
            break;

        case PAGE_MORE:
            if (hit(tx, ty, 368, 8, 100, 42)) {
                ui_go_back(loc);
                return true;
            }
            for (int i = 0; i < 12; i++) {
                int x = 11 + (i % 4) * 117;
                int y = 58 + (i / 4) * 86;
                if (hit(tx, ty, x, y, 107, 76)) {
                    if (i == 11) {
                        enqueue_cmd(CMD_REFRESH);
                        ui_go_back(loc);
                        return true;
                    }
                    static const DeskPage kMap[11] = {
                        PAGE_HOME, PAGE_PC, PAGE_MUSIC, PAGE_MARKETS,
                        PAGE_RADAR, PAGE_WEATHER, PAGE_COMMS, PAGE_TIMER,
                        PAGE_CLIP, PAGE_PIN, PAGE_SETTINGS
                    };
                    loc.prev_page = (kMap[i] == PAGE_HOME) ? PAGE_HOME : PAGE_MORE;
                    loc.page = kMap[i];
                    if (loc.page == PAGE_MARKETS) loc.markets_news_mode = false;
                    if (loc.page == PAGE_RADAR) enqueue_cmd(CMD_FETCH_RADAR);
                    if (loc.page == PAGE_COMMS) enqueue_cmd(CMD_FETCH_COMMS);
                    if (loc.page == PAGE_CLIP)  enqueue_cmd(CMD_FETCH_CLIP);
                    if (loc.page == PAGE_PIN)   enqueue_cmd(CMD_FETCH_PIN);
                    if (loc.page == PAGE_MARKETS && st.nnews == 0) enqueue_cmd(CMD_NEWS_CAT, st.news_cat);
                    return true;
                }
            }
            break;

        case PAGE_MARKETS:
            if (!loc.markets_news_mode) {
                if (hit(tx, ty, 12, 8, 92, 42)) { ui_go_back(loc); return true; }
                if (hit(tx, ty, 118, 8, 116, 42)) { loc.markets_losers = false; return true; }
                if (hit(tx, ty, 244, 8, 116, 42)) { loc.markets_losers = true; return true; }
                if (hit(tx, ty, 372, 8, 96, 42)) {
                    loc.markets_news_mode = true;
                    if (st.nnews == 0) enqueue_cmd(CMD_NEWS_CAT, st.news_cat);
                    return true;
                }
                const StockQuote *list = loc.markets_losers ? st.lose : st.win;
                int cnt = loc.markets_losers ? st.nlose : st.nwin;
                if (cnt == 0) { list = st.stk; cnt = st.nstk; }
                if (cnt > 4) cnt = 4;
                for (int r = 0; r < cnt; r++) {
                    if (list[r].sym[0] && hit(tx, ty, 12, 60 + r * 63, 456, 56)) {
                        st.detail = StockDetail{};
                        st.detail.loading = true;
                        strncpy(st.detail.name, list[r].name, sizeof(st.detail.name) - 1);
                        strncpy(st.detail.sym, list[r].sym, sizeof(st.detail.sym) - 1);
                        enqueue_cmd(CMD_OPEN_DETAIL, 0, list[r].sym);
                        // Preserve loc.prev_page so Back from Markets still returns to Apps/Home
                        loc.page = PAGE_STOCK_DETAIL;
                        return true;
                    }
                }
            } else {
                if (hit(tx, ty, 12, 8, 104, 42)) { loc.markets_news_mode = false; return true; }
                if (hit(tx, ty, 356, 8, 112, 42)) {
                    st.news_cat = (uint8_t)((st.news_cat + 1) % 6);
                    st.news_loading = true;
                    enqueue_cmd(CMD_NEWS_CAT, st.news_cat);
                    return true;
                }
                for (int r = 0; r < st.nnews && r < 3; r++) {
                    if (hit(tx, ty, 12, 60 + r * 84, 456, 76)) {
                        loc.markets_news_sel = (uint8_t)r;
                        // Preserve loc.prev_page so Back from Markets still returns to Apps/Home
                        loc.page = PAGE_NEWS_READER;
                        return true;
                    }
                }
            }
            break;

        case PAGE_NEWS_READER:
            if (hit(tx, ty, 12, 8, 92, 42)) {
                loc.page = PAGE_MARKETS;
                loc.markets_news_mode = true;
                return true;
            }
            break;

        case PAGE_STOCK_DETAIL:
            if (hit(tx, ty, 12, 8, 112, 42)) {
                loc.page = PAGE_MARKETS;
                loc.markets_news_mode = false;
                return true;
            }
            if (!st.detail.loading && st.detail.valid && st.detail.sym[0]) {
                for (int r = 0; r < 4; r++) {
                    if (hit(tx, ty, 256 + r * 51, 68, 46, 40)) {
                        st.detail.range = (uint8_t)r;
                        st.detail.loading = true;
                        enqueue_cmd(CMD_OPEN_DETAIL, r, st.detail.sym);
                        return true;
                    }
                }
            }
            break;

        case PAGE_RADAR:
            if (hit(tx, ty, 12, 8, 92, 42)) { ui_go_back(loc); return true; }
            if (hit(tx, ty, 364, 8, 104, 42)) { enqueue_cmd(CMD_FETCH_RADAR); return true; }
            if (st.naircraft > 1 && hit(tx, ty, 272, 248, 93, 58)) {
                loc.radar_sel = (uint8_t)((loc.radar_sel + st.naircraft - 1) % st.naircraft);
                return true;
            }
            if (st.naircraft > 1 && hit(tx, ty, 375, 248, 93, 58)) {
                loc.radar_sel = (uint8_t)((loc.radar_sel + 1) % st.naircraft);
                return true;
            }
            if (hit(tx, ty, 12, 60, 248, 246) && st.naircraft > 0) {
                int best = loc.radar_sel, best_d = 99999;
                for (int i = 0; i < st.naircraft; i++) {
                    float d = st.aircraft[i].dist > 50.0f ? 50.0f : st.aircraft[i].dist;
                    float pr = (d / 50.0f) * 88.0f;
                    float br = (float)st.aircraft[i].bearing * 0.01745329f;
                    int ax = 136 + (int)lroundf(sinf(br) * pr);
                    int ay = 183 - (int)lroundf(cosf(br) * pr);
                    int dist2 = (tx - ax) * (tx - ax) + (ty - ay) * (ty - ay);
                    if (dist2 < best_d) { best_d = dist2; best = i; }
                }
                if (best_d < 30 * 30) { loc.radar_sel = (uint8_t)best; return true; }
            }
            break;

        case PAGE_WEATHER:
            if (hit(tx, ty, 12, 8, 92, 42)) { ui_go_back(loc); return true; }
            if (hit(tx, ty, 364, 8, 104, 42)) { enqueue_cmd(CMD_REFRESH); return true; }
            break;

        case PAGE_MUSIC:
            if (hit(tx, ty, 12, 8, 92, 42)) { ui_go_back(loc); return true; }
            if (hit(tx, ty, 370, 8, 98, 42)) {
                st.spk_muted = st.spk_muted ? 0 : 1;
                hold_flag(g_hold_spk_until_ms, loc.now_ms);
                enqueue_cmd(CMD_MUSIC_MUTE);
                return true;
            }
            if (hit(tx, ty, 168, 184, 88, 58)) { enqueue_cmd(CMD_MUSIC_PREV); return true; }
            if (hit(tx, ty, 266, 180, 102, 64)) {
                bool is_play = (strcmp(st.m_state, "playing") == 0);
                strncpy(st.m_state, is_play ? "paused" : "playing", sizeof(st.m_state) - 1);
                hold_flag(g_hold_play_until_ms, loc.now_ms);
                enqueue_cmd(CMD_MUSIC_PLAYPAUSE);
                return true;
            }
            if (hit(tx, ty, 378, 184, 88, 58)) { enqueue_cmd(CMD_MUSIC_NEXT); return true; }
            if (hit(tx, ty, 168, 128, 298, 40) && st.m_dur > 0) {
                int pos = ((tx - 168) * st.m_dur) / 298;
                st.m_pos = pos;
                st.m_pos_sample_ms = loc.now_ms;
                hold_flag(g_hold_seek_until_ms, loc.now_ms);
                enqueue_cmd(CMD_MUSIC_SEEK, pos);
                return true;
            }
            if (hit(tx, ty, 22, 261, 60, 40)) {
                int v = (int)st.m_vol - 10; if (v < 0) v = 0;
                st.m_vol = (uint8_t)v;
                hold_flag(g_hold_vol_until_ms, loc.now_ms);
                enqueue_cmd(CMD_MUSIC_VOL, v);
                return true;
            }
            if (hit(tx, ty, 398, 261, 60, 40)) {
                int v = (int)st.m_vol + 10; if (v > 100) v = 100;
                st.m_vol = (uint8_t)v;
                hold_flag(g_hold_vol_until_ms, loc.now_ms);
                enqueue_cmd(CMD_MUSIC_VOL, v);
                return true;
            }
            if (hit(tx, ty, 96, 258, 244, 46)) {
                int v = ((tx - 96) * 100) / 244;
                if (v < 0) v = 0;
                if (v > 100) v = 100;
                st.m_vol = (uint8_t)v;
                hold_flag(g_hold_vol_until_ms, loc.now_ms);
                enqueue_cmd(CMD_MUSIC_VOL, v);
                return true;
            }
            break;

        case PAGE_PC:
            if (hit(tx, ty, 12, 8, 92, 42)) { ui_go_back(loc); return true; }
            if (loc.pc_deck_mode == 0) {
                if (hit(tx, ty, 350, 8, 118, 42)) { loc.pc_deck_mode = 1; return true; }
            } else {
                if (hit(tx, ty, 364, 8, 104, 42)) { loc.pc_deck_mode = 0; return true; }
                if (hit(tx, ty, 12,  62, 108, 76)) {
                    st.mic_muted = st.mic_muted ? 0 : 1;
                    hold_flag(g_hold_mic_until_ms, loc.now_ms);
                    enqueue_cmd(CMD_DECK_MIC_MUTE);
                    return true;
                }
                if (hit(tx, ty, 128, 62, 108, 76)) {
                    st.spk_muted = st.spk_muted ? 0 : 1;
                    hold_flag(g_hold_spk_until_ms, loc.now_ms);
                    enqueue_cmd(CMD_DECK_SPK_MUTE);
                    return true;
                }
                if (hit(tx, ty, 244, 62, 108, 76)) { enqueue_cmd(CMD_DECK_LOCK); return true; }
                if (hit(tx, ty, 360, 62, 108, 76)) { enqueue_cmd(CMD_DECK_DISPLAY_SLEEP); return true; }
                if (hit(tx, ty, 12,  148, 108, 76)) { enqueue_cmd(CMD_DECK_FOCUS); return true; }
                if (hit(tx, ty, 128, 148, 108, 76)) { enqueue_cmd(CMD_DECK_PIN_CLIP); return true; }
                if (hit(tx, ty, 244, 148, 108, 76)) { enqueue_cmd(CMD_DECK_POWER); return true; }
                if (hit(tx, ty, 360, 148, 108, 76)) { enqueue_cmd(CMD_DECK_AUDIO); return true; }
                if (hit(tx, ty, 22, 246, 68, 50)) {
                    int b = (st.pc_bright >= 0 ? st.pc_bright : 50) - 10; if (b < 0) b = 0;
                    st.pc_bright = (int8_t)b;
                    hold_flag(g_hold_brt_until_ms, loc.now_ms);
                    enqueue_cmd(CMD_DECK_BRIGHTNESS, b);
                    return true;
                }
                if (hit(tx, ty, 390, 246, 68, 50)) {
                    int b = (st.pc_bright >= 0 ? st.pc_bright : 50) + 10; if (b > 100) b = 100;
                    st.pc_bright = (int8_t)b;
                    hold_flag(g_hold_brt_until_ms, loc.now_ms);
                    enqueue_cmd(CMD_DECK_BRIGHTNESS, b);
                    return true;
                }
                if (hit(tx, ty, 106, 250, 268, 48)) {
                    int b = ((tx - 106) * 100) / 268;
                    if (b < 0) b = 0;
                    if (b > 100) b = 100;
                    st.pc_bright = (int8_t)b;
                    hold_flag(g_hold_brt_until_ms, loc.now_ms);
                    enqueue_cmd(CMD_DECK_BRIGHTNESS, b);
                    return true;
                }
            }
            break;

        case PAGE_COMMS:
            if (hit(tx, ty, 12, 8, 92, 42)) { ui_go_back(loc); return true; }
            if (hit(tx, ty, 12,  58, 146, 42)) { loc.comms_tab = 0; return true; }
            if (hit(tx, ty, 167, 58, 146, 42)) { loc.comms_tab = 1; return true; }
            if (hit(tx, ty, 322, 58, 146, 42)) { loc.comms_tab = 2; return true; }
            if (loc.comms_tab == 2 && hit(tx, ty, 354, 8, 114, 42)) {
                enqueue_cmd(CMD_NOTIF_CLEAR_ALL);
                st.nnotifs = 0; st.notif_cnt = 0;
                return true;
            }
            if (loc.comms_tab == 2) {
                for (int r = 0; r < st.nnotifs && r < 3; r++) {
                    if (hit(tx, ty, 388, 120 + r * 60 + 4, 66, 42)) {
                        enqueue_cmd(CMD_NOTIF_DISMISS, 0, st.notifs[r].id);
                        return true;
                    }
                }
            }
            break;

        case PAGE_TIMER: {
            if (hit(tx, ty, 12, 8, 92, 42)) { ui_go_back(loc); return true; }
            static const int kPre[4] = {5, 15, 25, 45};
            for (int i = 0; i < 4; i++) {
                int px = 242 + (i % 2) * 110, py = 74 + (i / 2) * 56;
                if (hit(tx, ty, px, py, 102, 48)) {
                    st.timer_preset = (int16_t)(kPre[i] * 60);
                    st.timer_left = st.timer_preset;
                    st.timer_running = false;
                    st.timer_done_alert = false;
                    return true;
                }
            }
            if (hit(tx, ty, 242, 190, 212, 54)) {
                if (st.timer_left <= 0) st.timer_left = st.timer_preset;
                st.timer_running = !st.timer_running;
                st.timer_done_alert = false;
                return true;
            }
            if (hit(tx, ty, 242, 252, 212, 44)) {
                st.timer_running = false;
                st.timer_done_alert = false;
                st.timer_left = st.timer_preset;
                return true;
            }
            break;
        }

        case PAGE_CLIP:
            if (hit(tx, ty, 12, 8, 92, 42)) { ui_go_back(loc); return true; }
            if (hit(tx, ty, 364, 8, 104, 42)) { enqueue_cmd(CMD_FETCH_CLIP); return true; }
            for (int r = 0; r < st.nclip && r < MAX_CLIPS; r++) {
                if (hit(tx, ty, 20, 70 + r * 58, 228, 52)) {
                    st.sel_clip = (uint8_t)r;
                    return true;
                }
            }
            break;

        case PAGE_PIN:
            if (hit(tx, ty, 12, 8, 92, 42)) { ui_go_back(loc); return true; }
            if (hit(tx, ty, 352, 8, 116, 42)) { enqueue_cmd(CMD_DECK_PIN_CLIP); return true; }
            break;

        case PAGE_SETTINGS:
            if (hit(tx, ty, 12, 8, 92, 42)) { ui_go_back(loc); return true; }
            if (hit(tx, ty, 364, 8, 104, 42) && on_reboot) { on_reboot(); return false; }
            if (hit(tx, ty, 22, 69, 64, 50)) {
                int b = (int)loc.brightness - 10; if (b < 10) b = 10;
                loc.brightness = (uint8_t)b; if (on_brightness) on_brightness(loc.brightness);
                return true;
            }
            if (hit(tx, ty, 394, 69, 64, 50)) {
                int b = (int)loc.brightness + 10; if (b > 100) b = 100;
                loc.brightness = (uint8_t)b; if (on_brightness) on_brightness(loc.brightness);
                return true;
            }
            if (hit(tx, ty, 102, 72, 276, 46)) {
                int b = 10 + ((tx - 102) * 90) / 276;
                if (b < 10) b = 10;
                if (b > 100) b = 100;
                loc.brightness = (uint8_t)b; if (on_brightness) on_brightness(loc.brightness);
                return true;
            }
            if (hit(tx, ty, 12,  138, 144, 56) && on_portal) { on_portal(); return true; }
            if (hit(tx, ty, 168, 138, 144, 56) && on_recalibrate) { on_recalibrate(); return true; }
            if (hit(tx, ty, 324, 138, 144, 56)) { enqueue_cmd(CMD_REFRESH); return true; }
            break;

        default: break;
    }
    return false;
}
