// Automated real-person UI + parser + navigation + edge-case stress harness.
// Compiles the EXACT glass_gfx.cpp, ui_screens.cpp, http_parser.cpp, qr.h.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <stdint.h>
#include <assert.h>

#include "cyd_config.h"
#include "app_state.h"
#include "net/http_parser.h"
#include "ui/ui_gfx_backend.h"
#include "ui/glass_gfx.h"
#include "ui/ui_screens.h"
#include "ui/smooth_fonts.h"

uint16_t g_album_art[ART_SIZE * ART_SIZE];
uint8_t  g_pin_thumb[PIN_THUMB_BYTES];
volatile bool g_album_art_ready = false;
volatile bool g_pin_thumb_ready = false;
volatile uint8_t g_active_page = PAGE_HOME;
volatile bool g_portal_requested = false;
AppState g_app_state{};

static uint16_t s_fb[DISPLAY_W * DISPLAY_H];
static int s_oob_pixels = 0;
static int s_renders = 0;
static int s_fails = 0;

static void check(bool cond, const char *msg) {
    if (!cond) {
        fprintf(stderr, "FAIL: %s\n", msg);
        s_fails++;
    }
}

static const SmoothFont *pick_smooth(UiFont f) {
    switch (f) {
        case UF_XS: return &SF_XS; case UF_SM: return &SF_SM;
        case UF_MD: return &SF_MD; case UF_LG: return &SF_LG;
        case UF_XL: return &SF_XL; default:    return &SF_SM;
    }
}
static const SmoothGlyph *find_glyph(const SmoothFont *sf, uint16_t cp) {
    for (uint16_t i = 0; i < sf->count; i++) if (sf->glyphs[i].cp == cp) return &sf->glyphs[i];
    return nullptr;
}
void gfx_begin_bus(void) {}
void gfx_end_bus(void) {}
void gfx_push_span(int x, int y, int w, const uint16_t *px) {
    if (y < 0 || y >= DISPLAY_H || !px || w <= 0) { s_oob_pixels++; return; }
    for (int i = 0; i < w; i++) {
        int xx = x + i;
        if (xx >= 0 && xx < DISPLAY_W) s_fb[y * DISPLAY_W + xx] = px[i];
    }
}
void gfx_push_rect(int x, int y, int w, int h, const uint16_t *px) {
    for (int j = 0; j < h; j++) gfx_push_span(x, y + j, w, px + j * w);
}
void gfx_draw_pixel(int x, int y, uint16_t c) {
    if (x < 0 || x >= DISPLAY_W || y < 0 || y >= DISPLAY_H) return;
    s_fb[y * DISPLAY_W + x] = c;
}
void gfx_fill_rect(int x, int y, int w, int h, uint16_t c) {
    for (int py = y; py < y + h; py++) {
        if (py < 0 || py >= DISPLAY_H) continue;
        for (int px = x; px < x + w; px++) if (px >= 0 && px < DISPLAY_W) s_fb[py * DISPLAY_W + px] = c;
    }
}
void gfx_draw_line(int x0, int y0, int x1, int y1, uint16_t c) {
    int dx = abs(x1 - x0), sx = x0 < x1 ? 1 : -1;
    int dy = -abs(y1 - y0), sy = y0 < y1 ? 1 : -1;
    int err = dx + dy;
    while (true) {
        gfx_draw_pixel(x0, y0, c);
        if (x0 == x1 && y0 == y1) break;
        int e2 = 2 * err;
        if (e2 >= dy) { err += dy; x0 += sx; }
        if (e2 <= dx) { err += dx; y0 += sy; }
    }
}
int gfx_text_width(const char *txt, UiFont font) {
    if (!txt) return 0;
    const SmoothFont *sf = pick_smooth(font);
    int w = 0;
    for (const char *p = txt; *p; p++) {
        const SmoothGlyph *g = find_glyph(sf, (uint8_t)*p);
        w += g ? g->adv : (sf->line_h / 2);
    }
    return w;
}
int gfx_text_height(UiFont font) { return pick_smooth(font)->line_h; }
void gfx_draw_text_raw(int x, int y, const char *txt, UiFont font, uint16_t fg, UiAlign align) {
    if (!txt) return;
    const SmoothFont *sf = pick_smooth(font);
    int cx = x;
    int tw = gfx_text_width(txt, font);
    if (align == UA_CENTER) cx -= tw / 2;
    else if (align == UA_RIGHT) cx -= tw;
    for (const char *p = txt; *p; p++) {
        const SmoothGlyph *g = find_glyph(sf, (uint8_t)*p);
        if (!g) { cx += sf->line_h / 2; continue; }
        uint32_t pi = 0;
        for (int r = 0; r < g->h; r++) for (int c = 0; c < g->w; c++, pi++) {
            uint8_t pk = sf->data[g->off + (pi >> 1)];
            uint8_t a4 = (pi & 1) ? (pk & 0x0F) : (pk >> 4);
            if (a4) gfx_draw_pixel(cx + g->xoff + c, y + g->yoff + r, fg);
        }
        cx += g->adv;
    }
}

static void noop_u8(uint8_t) {}
static void noop(void) {}

static void tap(AppState &st, UiLocal &loc, int x, int y) {
    loc.now_ms += 200;
    ui_handle_tap(x, y, st, loc, noop_u8, noop, noop, noop);
    ui_render_page(st, loc, true);
    s_renders++;
}

int main(void) {
    AppState st{};
    UiLocal loc{};
    loc.page = PAGE_HOME;
    loc.brightness = 80;
    st.timer_preset = 1500;
    st.timer_left = 1500;

    // 1. Cold empty state — tap EVERY screen before any data arrives
    ui_render_page(st, loc, true);
    tap(st, loc, 418, 280); // Apps
    check(loc.page == PAGE_MORE, "Home -> Apps");

    // Check EVERY app launched from Apps returns BACK to Apps!
    struct AppBtn { int x, y; DeskPage exp; const char *nm; };
    AppBtn apps[10] = {
        {180, 96,  PAGE_PC,       "PC"},
        {298, 96,  PAGE_MUSIC,    "Media"},
        {415, 96,  PAGE_MARKETS,  "Markets"},
        {64,  182, PAGE_RADAR,    "Radar"},
        {180, 182, PAGE_WEATHER,  "Weather"},
        {298, 182, PAGE_COMMS,    "Comms"},
        {415, 182, PAGE_TIMER,    "Timer"},
        {64,  268, PAGE_CLIP,     "Clip"},
        {180, 268, PAGE_PIN,      "Pin"},
        {298, 268, PAGE_SETTINGS, "Settings"},
    };
    for (const auto &a : apps) {
        tap(st, loc, a.x, a.y);
        check(loc.page == a.exp, a.nm);
        // Tap Back button (< Apps)
        tap(st, loc, 58, 29);
        if (loc.page != PAGE_MORE) {
            fprintf(stderr, "FAIL: %s Back went to page %d instead of PAGE_MORE(%d)\n", a.nm, (int)loc.page, (int)PAGE_MORE);
            s_fails++;
            loc.page = PAGE_MORE;
        }
    }

    // 2. Test Markets cold + populated + News + Back + Reader + Stock Detail
    tap(st, loc, 415, 96); // Apps -> Markets (prev_page = PAGE_MORE)
    check(loc.page == PAGE_MARKETS, "Open Markets from Apps");
    tap(st, loc, 420, 29); // News button
    check(loc.markets_news_mode == true, "Markets -> News mode");
    tap(st, loc, 412, 29); // Next Cat x7 (wrap around)
    for (int i = 0; i < 6; i++) tap(st, loc, 412, 29);
    tap(st, loc, 64, 29); // Quotes button
    check(loc.markets_news_mode == false, "News -> Quotes mode");
    tap(st, loc, 64, 29); // Back -> should return to Apps!
    check(loc.page == PAGE_MORE, "Markets Back -> Apps");
    tap(st, loc, 418, 29); // Close Apps -> Home
    check(loc.page == PAGE_HOME, "Apps Close -> Home");

    // 3. Feed real TSV data including nasty edge cases (UTF-8, NaN, empty, long strings, bad clip idx)
    char lines[][300] = {
        "clock\t19:35\tSat, 26 Dec\tSample City",
        "weather\t24\t24\t58\t15\t0\tpartly\tPartly cloudy\t07:09\t18:08",
        "idx\tNIFTY 50\t25280.40\t-0.96\t87,76,54,36,15,45,38,33,21,21,21,10,14,12,0,10\t^NSEI",
        "idx\tSENSEX\tNaN\tInf\t10,20,30\t^BSESN",
        "win\tRELIANCE\t1228.80\t2.50\t10,20,30,40,50\tRELIANCE.NS",
        "win\tTCS\t4218.00\t1.10\t40,35,30,45\tTCS.NS",
        "lose\tINFY\t1894.00\t-1.20\t50,40,30,20\tINFY.NS",
        "win\tHDFC\t1700.00\t0.50\t10,10,10\tHDFCBANK.NS", // flat sparkline span=0 check
        "cal\t20:00\tTeam sync \xE2\x80\x94 Q4 review",
    };
    for (auto &ln : lines) parse_state_line(st, ln);
    check(st.nidx == 2 && isfinite(st.idx[1].value), "NaN/Inf sanitized");
    check(strstr(st.cal[0].title, "-") != nullptr, "UTF-8 em-dash mapped to ASCII -");

    char nln[] = "item\tET\t5m\tEV share rally \xE2\x80\x93 Q4 \xE2\x80\x9CHuge\xE2\x80\x9D\tSummary \xE2\x80\xA6 test";
    parse_news_line(st, nln);
    check(st.nnews == 1, "Parsed news item");

    // 4. Hammer Markets from Home: open News, open Reader, Back to News, Back to Quotes, open Stock Detail, Back to Quotes, Back to Home!
    tap(st, loc, 350, 200); // Home Markets card
    check(loc.page == PAGE_MARKETS, "Home -> Markets");
    tap(st, loc, 300, 29); // Losers
    check(loc.markets_losers == true, "Markets Losers");
    tap(st, loc, 180, 29); // Gainers
    check(loc.markets_losers == false, "Markets Gainers");
    tap(st, loc, 200, 88); // Tap row 0 -> Stock Detail
    check(loc.page == PAGE_STOCK_DETAIL, "Markets row -> Stock Detail");
    // Check rendering detail while valid/empty/loading/failed
    st.detail.loading = true; ui_render_page(st, loc, true);
    st.detail.loading = false; st.detail.failed = true; ui_render_page(st, loc, true);
    char sln1[] = "name\tReliance";
    char sln2[] = "pts\t10,20,30,40,50,60,70,80";
    char sln3[] = "price\t1228.80";
    parse_stock_line(st, sln1); parse_stock_line(st, sln2); parse_stock_line(st, sln3);
    st.detail.failed = false; ui_render_page(st, loc, true);
    for (int r = 0; r < 4; r++) tap(st, loc, 275 + r * 51, 88); // range 1D/1W/1M/1Y
    tap(st, loc, 64, 29); // Back -> Markets Quotes
    check(loc.page == PAGE_MARKETS && !loc.markets_news_mode, "Stock Detail Back -> Quotes");

    tap(st, loc, 420, 29); // News mode
    check(loc.markets_news_mode == true, "Quotes -> News");
    tap(st, loc, 200, 96); // Open article 0
    check(loc.page == PAGE_NEWS_READER, "News -> Reader");
    tap(st, loc, 58, 29); // Back -> News mode
    check(loc.page == PAGE_MARKETS && loc.markets_news_mode, "Reader Back -> News");
    tap(st, loc, 58, 29); // Quotes
    check(loc.page == PAGE_MARKETS && !loc.markets_news_mode, "News -> Quotes");
    tap(st, loc, 58, 29); // Back -> Home
    check(loc.page == PAGE_HOME, "Markets Back -> Home");

    // 5. **REAL BUG HUNT**: Open Markets from APPS, enter News -> Reader -> Back -> Quotes -> Back!
    tap(st, loc, 418, 280); // Home -> Apps
    tap(st, loc, 415, 96);  // Apps -> Markets
    check(loc.page == PAGE_MARKETS && loc.prev_page == PAGE_MORE, "Apps -> Markets sets prev_page=MORE");
    tap(st, loc, 200, 88);  // Markets row 0 -> Stock Detail (this overwrites prev_page=MARKETS!)
    tap(st, loc, 64, 29);   // Stock Detail Back -> Markets
    tap(st, loc, 64, 29);   // Markets Back -> EXPECT PAGE_MORE (APPS) — CATCH BUG!
    if (loc.page != PAGE_MORE) {
        fprintf(stderr, "REAL BUG FOUND: Markets -> Stock Detail -> Back -> Back went to %d instead of PAGE_MORE(%d)!\n",
                (int)loc.page, (int)PAGE_MORE);
        s_fails++;
    }

    // 6. Clip > 78 bytes QR guard + bad indices
    char c1[] = "clip\t-1\tbad"; parse_clip_line(st, c1);
    char c2[] = "clip\t99\tbad"; parse_clip_line(st, c2);
    char c3[] = "clip\t0\thttps://example.com/a-very-long-url-that-exceeds-seventy-eight-bytes-easily-1234567890";
    parse_clip_line(st, c3);
    check(st.nclip == 1, "Clip index bounds enforced");
    loc.page = PAGE_CLIP; ui_render_page(st, loc, true);

    // 7. Swipe ring full loop both ways + partial updates
    loc.page = PAGE_HOME;
    for (int i = 0; i < 5; i++) { ui_handle_swipe(1, st, loc); ui_render_page(st, loc, true); }
    check(loc.page == PAGE_HOME, "Swipe +1 full ring");
    for (int i = 0; i < 5; i++) { ui_handle_swipe(-1, st, loc); ui_render_page(st, loc, true); }
    check(loc.page == PAGE_HOME, "Swipe -1 full ring");
    ui_redraw_home_clock(st);
    ui_redraw_music_progress(st, loc);
    ui_redraw_home_music_bar(st, loc);
    ui_redraw_music_volume(st);
    ui_redraw_pc_brightness(st);
    ui_redraw_settings_brightness(50);
    ui_redraw_timer_ring(st);
    ui_redraw_pc_live_metrics(st);
    ui_animate_page_dots(PAGE_HOME, PAGE_RADAR);

    // 8. Extreme numeric stress (divide-by-zero checks)
    st.m_dur = 0; st.m_pos = 999; st.timer_preset = 0; st.timer_left = 0;
    st.ndays = 4; st.days[0].lo = 25; st.days[0].hi = 25;
    loc.page = PAGE_WEATHER; ui_render_page(st, loc, true);
    loc.page = PAGE_TIMER; ui_render_page(st, loc, true);
    loc.page = PAGE_MUSIC; ui_render_page(st, loc, true);
    // Test music tap with dur=0 and volume bounds
    tap(st, loc, 300, 148);
    tap(st, loc, 50, 280);
    tap(st, loc, 430, 280);

    printf("STRESS DONE: renders=%d oob=%d fails=%d\n", s_renders, s_oob_pixels, s_fails);
    return (s_fails == 0 && s_oob_pixels == 0) ? 0 : 1;
}
