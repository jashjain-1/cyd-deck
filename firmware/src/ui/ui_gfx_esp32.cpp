// ESP32 TFT_eSPI backend with fast 4-bit anti-aliased Plus Jakarta Sans (PROGMEM, 0 B RAM)
// Pushes one single tight SPI span per glyph row (eliminates visible top-to-bottom scan!).
#if defined(ESP_PLATFORM) || defined(ARDUINO)
#include "ui_gfx_backend.h"
#include "glass_gfx.h"
#include "smooth_fonts.h"
#include "cyd_config.h"
#include "app_state.h"
#include <TFT_eSPI.h>
#include <string.h>

extern TFT_eSPI g_tft;

static inline const SmoothFont *pick_smooth(UiFont f) {
    switch (f) {
        case UF_XS: return &SF_XS;
        case UF_SM: return &SF_SM;
        case UF_MD: return &SF_MD;
        case UF_LG: return &SF_LG;
        case UF_XL: return &SF_XL;
        default:    return &SF_SM;
    }
}

static const SmoothGlyph *find_glyph(const SmoothFont *sf, uint16_t cp) {
    const SmoothGlyph *gs = sf->glyphs;
    // EffiSkill O(1) direct index for standard 95-glyph ASCII fonts (SF_XS..SF_LG)
    if (sf->count == 95 && cp >= 32 && cp <= 126) {
        return &gs[cp - 32];
    }
    for (uint16_t i = 0; i < sf->count; i++) {
        if (pgm_read_word(&gs[i].cp) == cp) return &gs[i];
    }
    return nullptr;
}

static bool s_bus_held = false;

void gfx_begin_bus(void) {
    if (g_spi_bus_mutex) {
        s_bus_held = (xSemaphoreTake(g_spi_bus_mutex, pdMS_TO_TICKS(500)) == pdTRUE);
    } else {
        s_bus_held = true;
    }
    if (s_bus_held) g_tft.startWrite();
}

void gfx_end_bus(void) {
    if (s_bus_held) {
        g_tft.endWrite();
        if (g_spi_bus_mutex) xSemaphoreGive(g_spi_bus_mutex);
        s_bus_held = false;
    }
}

void gfx_push_span(int x, int y, int w, const uint16_t *pixels) {
    if (!s_bus_held || y < 0 || y >= DISPLAY_H || w <= 0 || !pixels) return;
    if (x < 0) { pixels -= x; w += x; x = 0; }
    if (x + w > DISPLAY_W) w = DISPLAY_W - x;
    if (w <= 0) return;
    g_tft.setAddrWindow(x, y, w, 1);
    g_tft.pushColors((uint16_t *)pixels, (uint32_t)w, true);
}

void gfx_push_rect(int x, int y, int w, int h, const uint16_t *pixels) {
    if (!s_bus_held || w <= 0 || h <= 0 || !pixels) return;
    g_tft.pushImage(x, y, w, h, (uint16_t *)pixels);
}

void gfx_draw_pixel(int x, int y, uint16_t c) {
    if (!s_bus_held || x < 0 || x >= DISPLAY_W || y < 0 || y >= DISPLAY_H) return;
    g_tft.drawPixel(x, y, c);
}

void gfx_fill_rect(int x, int y, int w, int h, uint16_t c) {
    if (!s_bus_held || w <= 0 || h <= 0) return;
    g_tft.fillRect(x, y, w, h, c);
}

void gfx_draw_line(int x0, int y0, int x1, int y1, uint16_t c) {
    if (!s_bus_held) return;
    g_tft.drawLine(x0, y0, x1, y1, c);
}

int gfx_text_width(const char *txt, UiFont font) {
    if (!txt || !txt[0]) return 0;
    const SmoothFont *sf = pick_smooth(font);
    int w = 0;
    for (const char *p = txt; *p; p++) {
        const SmoothGlyph *g = find_glyph(sf, (uint8_t)*p);
        if (g) w += (int)pgm_read_byte(&g->adv);
        else w += (int)(sf->line_h / 2);
    }
    return w;
}

int gfx_text_height(UiFont font) {
    return (int)pick_smooth(font)->line_h;
}

void gfx_draw_text_raw(int x, int y, const char *txt, UiFont font, uint16_t fg, UiAlign align) {
    if (!s_bus_held || !txt || !txt[0]) return;
    const SmoothFont *sf = pick_smooth(font);
    int total_w = gfx_text_width(txt, font);
    int cx = x;
    if (align == UA_CENTER) cx -= total_w / 2;
    else if (align == UA_RIGHT) cx -= total_w;

    uint16_t row[96];
    for (const char *p = txt; *p; p++) {
        const SmoothGlyph *g = find_glyph(sf, (uint8_t)*p);
        if (!g) { cx += sf->line_h / 2; continue; }
        uint8_t gw = pgm_read_byte(&g->w);
        uint8_t gh = pgm_read_byte(&g->h);
        int8_t  xo = (int8_t)pgm_read_byte(&g->xoff);
        int8_t  yo = (int8_t)pgm_read_byte(&g->yoff);
        uint8_t adv = pgm_read_byte(&g->adv);
        uint32_t off = pgm_read_dword(&g->off);

        if (gw > 0 && gh > 0 && gw <= 96) {
            int gx = cx + xo;
            int gy = y + yo;
            int dx0 = gx < 0 ? -gx : 0;
            int dx1 = (gx + gw > DISPLAY_W) ? (DISPLAY_W - gx) : gw;
            uint32_t px_base = 0;
            for (int r = 0; r < gh; r++, px_base += gw) {
                int py = gy + r;
                if (py < 0 || py >= DISPLAY_H || dx0 >= dx1) continue;
                uint16_t bg = surface_pixel(gx + dx0, py);
                int first = -1, last = -1;
                for (int c = dx0; c < dx1; c++) {
                    uint32_t idx = px_base + (uint32_t)c;
                    uint8_t packed = pgm_read_byte(&sf->data[off + (idx >> 1)]);
                    uint8_t a4 = (idx & 1) ? (packed & 0x0F) : ((packed >> 4) & 0x0F);
                    if (a4 == 0) {
                        row[c] = bg;
                    } else {
                        row[c] = (a4 == 15) ? fg : blend565(bg, fg, (uint8_t)(a4 * 17u));
                        if (first < 0) first = c;
                        last = c;
                    }
                }
                if (first >= 0) {
                    int span_w = last - first + 1;
                    g_tft.setAddrWindow(gx + first, py, span_w, 1);
                    g_tft.pushColors(&row[first], (uint32_t)span_w, true);
                }
            }
        }
        cx += adv;
    }
}
#endif
