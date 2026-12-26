// Unified RGB565 graphics backend:
//   - On ESP32: inline calls to TFT_eSPI (zero overhead, sole owner on ui_task)
//   - On host simulator: writes into an in-memory 480x320 RGB565 framebuffer -> PNG/PPM
#pragma once
#include <stdint.h>
#include <stddef.h>

// Font semantic slots
enum UiFont : uint8_t {
    UF_XS = 0, // ~9-10 px uppercase micro labels / badges
    UF_SM = 1, // ~13-14 px body rows / buttons
    UF_MD = 2, // ~16-18 px titles / card headers / values
    UF_LG = 3, // ~24-26 px section hero values
    UF_XL = 4  // ~44-48 px numeric clock / temp / timer
};

// Alignment for text rendering
enum UiAlign : uint8_t {
    UA_LEFT   = 0,
    UA_CENTER = 1,
    UA_RIGHT  = 2
};

// Fast integer RGB565 helpers (R:5 G:6 B:5)
constexpr uint16_t rgb565(uint8_t r, uint8_t g, uint8_t b) {
    return (uint16_t)(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3));
}

inline uint16_t blend565(uint16_t dst, uint16_t src, uint8_t alpha) {
    if (alpha == 0) return dst;
    if (alpha == 255) return src;
    uint32_t a = alpha + 1u;
    uint32_t ia = 256u - a;
    uint32_t dr = (dst >> 11) & 0x1F, dg = (dst >> 5) & 0x3F, db = dst & 0x1F;
    uint32_t sr = (src >> 11) & 0x1F, sg = (src >> 5) & 0x3F, sb = src & 0x1F;
    uint32_t r = (sr * a + dr * ia) >> 8;
    uint32_t g = (sg * a + dg * ia) >> 8;
    uint32_t b = (sb * a + db * ia) >> 8;
    return (uint16_t)((r << 11) | (g << 5) | b);
}

void gfx_begin_bus(void);
void gfx_end_bus(void);
void gfx_push_span(int x, int y, int w, const uint16_t *pixels);
void gfx_push_rect(int x, int y, int w, int h, const uint16_t *pixels);
void gfx_draw_pixel(int x, int y, uint16_t c);
void gfx_fill_rect(int x, int y, int w, int h, uint16_t c);
void gfx_draw_line(int x0, int y0, int x1, int y1, uint16_t c);
void gfx_draw_text_raw(int x, int y, const char *txt, UiFont font, uint16_t fg, UiAlign align);
int  gfx_text_width(const char *txt, UiFont font);
int  gfx_text_height(UiFont font);
