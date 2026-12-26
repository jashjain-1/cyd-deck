// Calm Spatial Obsidian Design System for 480x320 RGB565
// High-legibility tonal surfaces, whisper-thin borders, bold optical typography,
// zero dated glossy plastic bevels, strict semantic color only.
#pragma once
#include <stdint.h>
#include "ui_gfx_backend.h"

namespace Col {
    // Matte obsidian dark canvas (zero RGB565 banding, ultra-fast flat/vertical draw)
    constexpr uint16_t BG_BASE    = rgb565(  8,   9,  12); // #08090C
    constexpr uint16_t BG_BOTTOM  = rgb565( 13,  15,  20); // #0D0F14

    // Tonal elevation surfaces (replaces heavy nested borders)
    constexpr uint16_t SURF_1     = rgb565( 19,  21,  27); // #13151B primary card
    constexpr uint16_t SURF_2     = rgb565( 27,  30,  38); // #1B1E26 button / control
    constexpr uint16_t SURF_3     = rgb565( 37,  41,  52); // #252934 elevated / pressed
    constexpr uint16_t BORDER     = rgb565( 39,  43,  53); // #272B35 subtle 1px contour
    constexpr uint16_t BORDER_HI  = rgb565( 62,  68,  82); // #3E4452 soft active rim
    constexpr uint16_t TRACK      = rgb565( 32,  36,  45); // #20242D progress/gauge track
    constexpr uint16_t HAIRLINE   = rgb565( 30,  34,  43); // #1E222B divider line

    // Ink hierarchy (WCAG AAA calibrated on dark obsidian)
    constexpr uint16_t WHITE      = rgb565(245, 247, 250); // #F5F7FA optical white
    constexpr uint16_t TXT_PRI    = rgb565(240, 243, 248); // #F0F3F8 primary (>14:1 CR)
    constexpr uint16_t TXT_SEC    = rgb565(154, 163, 178); // #9AA3B2 secondary (>6.8:1 CR)
    constexpr uint16_t TXT_DIM    = rgb565(128, 137, 153); // #808999 >=4.73:1 WCAG AA on SURF_1/2
    constexpr uint16_t DARK_INK   = rgb565( 10,  12,  16); // #0A0C10 ink on white/bright pills

    // Calibrated semantic-only accents
    constexpr uint16_t EMERALD    = rgb565( 52, 211, 153); // #34D399 Positive / Live / Accept
    constexpr uint16_t EMERALD_BG = rgb565( 18,  46,  38); // #122E26 Soft tinted surface
    constexpr uint16_t CORAL      = rgb565(248, 113, 113); // #F87171 Negative / Offline / Decline
    constexpr uint16_t CORAL_BG   = rgb565( 52,  22,  24); // #341618 Soft tinted surface
    constexpr uint16_t AMBER      = rgb565(251, 191,  36); // #FBBF24 Sun / Warning / Selected
    constexpr uint16_t AMBER_BG   = rgb565( 50,  38,  14); // #32260E Soft tinted surface
    constexpr uint16_t SKY        = rgb565( 96, 165, 250); // #60A5FA Rain / Info
    constexpr uint16_t SCRIM      = rgb565(  0,   0,   0);

    // Back-compat aliases for any helper code
    constexpr uint16_t GLASS_TOP  = SURF_2;
    constexpr uint16_t GLASS_BOT  = SURF_1;
    constexpr uint16_t ACCENT     = rgb565(214, 222, 235);
}

// Fast O(1) surface stack (enables crisp zero-halo anti-aliased text & rounded corners)
uint16_t bg_pixel(int x, int y);
void glass_push_surface(int x, int y, int w, int h, int r, uint16_t fill_col, uint8_t fill_alpha = 255);
void glass_pop_surface(void);
void glass_reset_surface(void);
uint16_t surface_pixel(int x, int y);

void draw_backdrop_rect(int x, int y, int w, int h);

// Crisp flat tonal cards, pills & badges (fast integer spans, no muddy halos)
void ui_card(int x, int y, int w, int h, int r, uint16_t fill = Col::SURF_1, uint16_t border = Col::BORDER);
void ui_pill(int x, int y, int w, int h, uint16_t fill, uint16_t fg, const char *label,
             UiFont font = UF_SM, uint16_t border = 0);
void ui_badge(int x, int y, int w, int h, uint16_t bg, uint16_t fg, const char *txt, UiFont font = UF_XS);

// Data visualization & icons
void glass_bar(int x, int y, int w, int h, int pct, uint16_t color, uint16_t track_col = Col::TRACK);
void glass_sparkline(int x, int y, int w, int h, const int8_t *pts, int n, uint16_t color, bool fill_area = true);
void glass_area_chart(int x, int y, int w, int h, const uint8_t *pts, int n, int prev_pt, uint16_t color);
void glass_arc_gauge(int cx, int cy, int r, int thick, int pct, uint16_t color, uint16_t bg_ring = Col::TRACK);
void draw_aa_circle_outline(int cx, int cy, int r, uint16_t color, uint8_t alpha = 140);
void draw_degree(int x, int y, int r, uint16_t color);
void draw_aa_line(int x0, int y0, int x1, int y1, uint16_t color);
void fill_circle_blend(int cx, int cy, int r, uint16_t color, uint8_t alpha);
void draw_rounded_bitmap_rgb565(int x, int y, int w, int h, int r, const uint16_t *rgb565_le, int src_w);
void draw_pin_1bpp_scaled(int x, int y, int dst_w, int dst_h, const uint8_t *src, int src_w, int src_h);

void draw_weather_icon(int cx, int cy, int size, const char *cond, bool is_day);
void draw_nav_icon(int cx, int cy, int which, uint16_t color);
void draw_media_glyph(int cx, int cy, int which, uint16_t color);
void draw_chevron_left(int cx, int cy, uint16_t color);
void draw_chevron_right(int cx, int cy, uint16_t color);
void draw_apps_grid_icon(int cx, int cy, uint16_t color);

void text_fit(int x, int y, int max_w, const char *txt, UiFont font, uint16_t fg, UiAlign align = UA_LEFT);
void text_wrap(int x, int y, int max_w, int max_lines, int line_h, const char *txt, UiFont font, uint16_t fg);
