#include "glass_gfx.h"
#include "cyd_config.h"
#include <math.h>
#include <string.h>
#include <stdlib.h>

// Fast O(1) solid-fill surface stack (4 levels).
// Avoids sqrtf() inside text/bar pixel loops -> ~6x faster SPI redraw on ESP32!
struct SurfLayer {
    int x, y, w, h, r;
    uint16_t fill;
};
static SurfLayer s_layers[4];
static int s_layer_cnt = 0;
static uint16_t s_row[DISPLAY_W]; // Shared scanline buffer (saves 960 B stack per call on cyd_ui!)

void glass_push_surface(int x, int y, int w, int h, int r, uint16_t fill_col, uint8_t fill_alpha) {
    (void)fill_alpha;
    if (s_layer_cnt < 4) s_layers[s_layer_cnt++] = SurfLayer{x, y, w, h, r, fill_col};
}
void glass_pop_surface(void) {
    if (s_layer_cnt > 0) s_layer_cnt--;
}
void glass_reset_surface(void) {
    s_layer_cnt = 0;
}

// Subtle vertical obsidian tone shift (zero banding, zero radial math)
uint16_t bg_pixel(int x, int y) {
    (void)x;
    if (y <= 0) return Col::BG_BASE;
    if (y >= DISPLAY_H - 1) return Col::BG_BOTTOM;
    return blend565(Col::BG_BASE, Col::BG_BOTTOM, (uint8_t)((y * 255) / DISPLAY_H));
}

uint16_t surface_pixel(int px, int py) {
    if (s_layer_cnt > 0) {
        const SurfLayer &L = s_layers[s_layer_cnt - 1];
        if (px >= L.x && px < L.x + L.w && py >= L.y && py < L.y + L.h) return L.fill;
    }
    return bg_pixel(px, py);
}

static inline uint16_t parent_fill_at(int px, int py) {
    for (int i = s_layer_cnt - 1; i >= 0; i--) {
        const SurfLayer &L = s_layers[i];
        if (px >= L.x && px < L.x + L.w && py >= L.y && py < L.y + L.h) return L.fill;
    }
    return bg_pixel(px, py);
}

static inline float sd_round_rect(float px, float py, float hw, float hh, float r) {
    float qx = fabsf(px) - hw + r;
    float qy = fabsf(py) - hh + r;
    float ox = qx > 0.0f ? qx : 0.0f;
    float oy = qy > 0.0f ? qy : 0.0f;
    float mn = qx > qy ? qx : qy;
    return sqrtf(ox * ox + oy * oy) + (mn < 0.0f ? mn : 0.0f) - r;
}

void draw_backdrop_rect(int x, int y, int w, int h) {
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > DISPLAY_W) w = DISPLAY_W - x;
    if (y + h > DISPLAY_H) h = DISPLAY_H - y;
    if (w <= 0 || h <= 0) return;
    for (int py = y; py < y + h; py++) {
        uint16_t c = bg_pixel(0, py);
        for (int i = 0; i < w; i++) s_row[i] = c;
        gfx_push_span(x, py, w, s_row);
    }
}

// Fast rounded tonal card with anti-aliased corners (uses flat spans in interior!)
void ui_card(int x, int y, int w, int h, int r, uint16_t fill, uint16_t border) {
    if (w <= 2 || h <= 2) return;
    if (r > w / 2) r = w / 2;
    if (r > h / 2) r = h / 2;
    bool has_border = (border != 0 && border != fill);

    int x0 = x < 0 ? 0 : x;
    int y0 = y < 0 ? 0 : y;
    int x1 = x + w > DISPLAY_W ? DISPLAY_W : x + w;
    int y1 = y + h > DISPLAY_H ? DISPLAY_H : y + h;
    int sw = x1 - x0;
    if (sw <= 0 || y0 >= y1) return;

    float cx = x + (w - 1) * 0.5f;
    float cy = y + (h - 1) * 0.5f;
    float hw = (w - 1) * 0.5f;
    float hh = (h - 1) * 0.5f;
    float fr = (float)r;

    uint16_t *row = s_row;
    for (int py = y0; py < y1; py++) {
        bool in_mid_y = (py >= y + r + 1 && py <= y + h - r - 2);
        if (in_mid_y) {
            // Fast path: flat interior span, border only on outer 1px
            for (int i = 0; i < sw; i++) row[i] = fill;
            if (has_border) {
                if (x0 == x) row[0] = border;
                if (x1 == x + w) row[sw - 1] = border;
            }
            gfx_push_span(x0, py, sw, row);
            continue;
        }
        uint16_t bg_line = (s_layer_cnt > 0) ? parent_fill_at(x0, py) : bg_pixel(0, py);
        for (int i = 0; i < sw; i++) {
            int px = x0 + i;
            if (px >= x + r + 1 && px <= x + w - r - 2) {
                if (has_border && (py == y || py == y + h - 1)) row[i] = border;
                else row[i] = fill;
                continue;
            }
            float d = sd_round_rect((float)px - cx, (float)py - cy, hw, hh, fr);
            if (d <= -1.0f) {
                row[i] = fill;
            } else if (d <= 0.55f) {
                uint16_t rim = has_border ? border : fill;
                if (d < -0.15f) {
                    row[i] = has_border ? blend565(fill, border, 235) : fill;
                } else {
                    float cov = 1.0f - (d + 0.15f) / 0.70f;
                    if (cov < 0.0f) cov = 0.0f;
                    row[i] = blend565(bg_line, rim, (uint8_t)(cov * 255.0f));
                }
            } else {
                row[i] = bg_line;
            }
        }
        gfx_push_span(x0, py, sw, row);
    }
}

void ui_pill(int x, int y, int w, int h, uint16_t fill, uint16_t fg, const char *label,
             UiFont font, uint16_t border) {
    int r = h / 2;
    ui_card(x, y, w, h, r, fill, border);
    if (label && label[0]) {
        glass_push_surface(x, y, w, h, r, fill);
        int th = gfx_text_height(font);
        text_fit(x + w / 2, y + (h - th) / 2, w - 12, label, font, fg, UA_CENTER);
        glass_pop_surface();
    }
}

void ui_badge(int x, int y, int w, int h, uint16_t bg, uint16_t fg, const char *txt, UiFont font) {
    int r = h / 2;
    ui_card(x, y, w, h, r, bg, 0);
    if (txt && txt[0]) {
        glass_push_surface(x, y, w, h, r, bg);
        int th = gfx_text_height(font);
        text_fit(x + w / 2, y + (h - th) / 2, w - 8, txt, font, fg, UA_CENTER);
        glass_pop_surface();
    }
}

void glass_bar(int x, int y, int w, int h, int pct, uint16_t color, uint16_t track_col) {
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;
    if (w <= 2 || h <= 1) return;
    int r = h / 2;
    int fill_w = (w * pct) / 100;
    if (pct > 0 && fill_w < h) fill_w = h;

    float cy = y + (h - 1) * 0.5f;
    float hh = (h - 1) * 0.5f;
    float cx = x + (w - 1) * 0.5f;
    float hw = (w - 1) * 0.5f;
    float fr = (float)r;
    uint16_t *row = s_row;
    int dw = w;
    if (x + dw > DISPLAY_W) dw = DISPLAY_W - x;
    if (x < 0 || dw <= 0) return;

    for (int py = y; py < y + h; py++) {
        if (py < 0 || py >= DISPLAY_H) continue;
        uint16_t base = surface_pixel(x, py);
        for (int i = 0; i < dw; i++) {
            int px = x + i;
            if (i >= r && i < dw - r) {
                row[i] = (i < fill_w) ? color : track_col;
                continue;
            }
            float d = sd_round_rect((float)px - cx, (float)py - cy, hw, hh, fr);
            if (d > 0.6f) { row[i] = base; continue; }
            uint16_t tc = (i < fill_w && fill_w > 0) ? color : track_col;
            if (d <= -0.2f) row[i] = tc;
            else {
                float cov = 1.0f - (d + 0.2f) / 0.8f;
                if (cov < 0.0f) cov = 0.0f;
                row[i] = blend565(base, tc, (uint8_t)(cov * 255.0f));
            }
        }
        gfx_push_span(x, py, dw, row);
    }
}

static inline void plot_blend(int x, int y, uint16_t color, uint8_t alpha) {
    if (x < 0 || x >= DISPLAY_W || y < 0 || y >= DISPLAY_H || alpha == 0) return;
    gfx_draw_pixel(x, y, blend565(surface_pixel(x, y), color, alpha));
}

void draw_aa_line(int x0, int y0, int x1, int y1, uint16_t color) {
    int dx = abs(x1 - x0), dy = abs(y1 - y0);
    if (dx == 0 && dy == 0) { gfx_draw_pixel(x0, y0, color); return; }
    bool steep = dy > dx;
    if (steep) { int t = x0; x0 = y0; y0 = t; t = x1; x1 = y1; y1 = t; }
    if (x0 > x1) { int t = x0; x0 = x1; x1 = t; t = y0; y0 = y1; y1 = t; }
    dx = x1 - x0; dy = y1 - y0;
    float grad = dx == 0 ? 1.0f : (float)dy / (float)dx;
    float intery = (float)y0;
    for (int x = x0; x <= x1; x++) {
        int iy = (int)floorf(intery);
        float frac = intery - (float)iy;
        uint8_t a1 = (uint8_t)((1.0f - frac) * 255.0f);
        uint8_t a2 = (uint8_t)(frac * 255.0f);
        if (steep) {
            plot_blend(iy, x, color, a1);
            plot_blend(iy + 1, x, color, a2);
        } else {
            plot_blend(x, iy, color, a1);
            plot_blend(x, iy + 1, color, a2);
        }
        intery += grad;
    }
}

void glass_sparkline(int x, int y, int w, int h, const int8_t *pts, int n, uint16_t color, bool fill_area) {
    if (!pts || n < 2 || w < 4 || h < 4) return;
    int mn = pts[0], mx = pts[0];
    for (int i = 1; i < n; i++) {
        if (pts[i] < mn) mn = pts[i];
        if (pts[i] > mx) mx = pts[i];
    }
    int span = mx - mn;
    if (span < 1) span = 1;

    int prev_x = x, prev_y = y + h - 1;
    for (int i = 0; i < n; i++) {
        int px = x + (i * (w - 1)) / (n - 1);
        int py = y + h - 2 - (((pts[i] - mn) * (h - 4)) / span);
        if (i > 0) {
            if (fill_area) {
                for (int cx = prev_x; cx <= px; cx++) {
                    float t = (px > prev_x) ? (float)(cx - prev_x) / (float)(px - prev_x) : 0.0f;
                    int cy = (int)(prev_y + t * (py - prev_y));
                    for (int fy = cy + 1; fy < y + h; fy++) {
                        uint8_t a = (uint8_t)(48 * (y + h - fy) / (h > 1 ? h : 1));
                        plot_blend(cx, fy, color, a);
                    }
                }
            }
            draw_aa_line(prev_x, prev_y, px, py, color);
            draw_aa_line(prev_x, prev_y + 1, px, py + 1, color);
        }
        prev_x = px; prev_y = py;
    }
    fill_circle_blend(prev_x, prev_y, 2, color, 255);
}

void glass_area_chart(int x, int y, int w, int h, const uint8_t *pts, int n, int prev_pt, uint16_t color) {
    if (!pts || n < 2 || w < 8 || h < 8) return;
    if (prev_pt >= 0 && prev_pt <= 100) {
        int ry = y + h - 2 - ((prev_pt * (h - 4)) / 100);
        for (int dx = 0; dx < w; dx += 8) {
            int ex = dx + 4 < w ? x + dx + 4 : x + w - 1;
            gfx_draw_line(x + dx, ry, ex, ry, Col::BORDER_HI);
        }
    }
    int prev_x = x, prev_y = y + h - 1;
    for (int i = 0; i < n; i++) {
        int px = x + (i * (w - 1)) / (n - 1);
        int v = pts[i] > 100 ? 100 : pts[i];
        int py = y + h - 2 - ((v * (h - 4)) / 100);
        if (i > 0) {
            for (int cx = prev_x; cx <= px; cx++) {
                float t = (px > prev_x) ? (float)(cx - prev_x) / (float)(px - prev_x) : 0.0f;
                int cy = (int)(prev_y + t * (py - prev_y));
                for (int fy = cy + 1; fy < y + h; fy++) {
                    uint8_t a = (uint8_t)(58 * (y + h - fy) / (h > 1 ? h : 1));
                    plot_blend(cx, fy, color, a);
                }
            }
            draw_aa_line(prev_x, prev_y, px, py, color);
            draw_aa_line(prev_x, prev_y + 1, px, py + 1, color);
        }
        prev_x = px; prev_y = py;
    }
    fill_circle_blend(prev_x, prev_y, 4, Col::WHITE, 235);
    fill_circle_blend(prev_x, prev_y, 2, color, 255);
}

void glass_arc_gauge(int cx, int cy, int r, int thick, int pct, uint16_t color, uint16_t bg_ring) {
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;
    float outer = (float)r;
    float inner = (float)(r - thick);
    int x0 = cx - r - 2; if (x0 < 0) x0 = 0;
    int x1 = cx + r + 2; if (x1 >= DISPLAY_W) x1 = DISPLAY_W - 1;
    int y0 = cy - r - 2; if (y0 < 0) y0 = 0;
    int y1 = cy + r + 2; if (y1 >= DISPLAY_H) y1 = DISPLAY_H - 1;
    float sweep = (float)pct * 6.2831853f / 100.0f;

    uint16_t *row = s_row;
    int sw = x1 - x0 + 1;
    // EffiSkill fast-reject squared integer radii before calling sqrtf/atan2f
    int min_r = r - thick - 2; if (min_r < 0) min_r = 0;
    int max_r = r + 2;
    int min_r2 = min_r * min_r;
    int max_r2 = max_r * max_r;
    for (int py = y0; py <= y1; py++) {
        int idy = py - cy;
        int idy2 = idy * idy;
        float dy = (float)idy;
        uint16_t base = surface_pixel(x0, py);
        for (int i = 0; i < sw; i++) {
            int px = x0 + i;
            int idx = px - cx;
            int d2 = idx * idx + idy2;
            if (d2 < min_r2 || d2 > max_r2) {
                row[i] = base;
                continue;
            }
            float dx = (float)idx;
            float dist = sqrtf((float)d2);
            if (dist < inner - 1.0f || dist > outer + 1.0f) {
                row[i] = base;
                continue;
            }
            float edge = 1.0f;
            if (dist < inner) edge = dist - (inner - 1.0f);
            else if (dist > outer) edge = 1.0f - (dist - outer);
            if (edge < 0.0f) edge = 0.0f;
            if (edge > 1.0f) edge = 1.0f;

            float ang = atan2f(dx, -dy);
            if (ang < 0.0f) ang += 6.2831853f;
            uint16_t ring = (ang <= sweep && pct > 0) ? color : bg_ring;
            row[i] = blend565(base, ring, (uint8_t)(edge * 255.0f));
        }
        gfx_push_span(x0, py, sw, row);
    }
}

void draw_aa_circle_outline(int cx, int cy, int r, uint16_t color, uint8_t alpha) {
    int step = r <= 4 ? 12 : (r <= 14 ? 6 : 2);
    for (int deg = 0; deg < 360; deg += step) {
        float rad = deg * 0.01745329f;
        plot_blend(cx + (int)lroundf(cosf(rad) * r), cy + (int)lroundf(sinf(rad) * r), color, alpha);
    }
}

void draw_degree(int x, int y, int r, uint16_t color) {
    float fr = (float)r;
    int lim = r + 2;
    uint16_t bg = surface_pixel(x, y);
    for (int dy = -lim; dy <= lim; dy++) {
        for (int dx = -lim; dx <= lim; dx++) {
            float d = fabsf(sqrtf((float)(dx * dx + dy * dy)) - fr);
            if (d < 1.15f) {
                float cov = 1.0f - (d / 1.15f);
                if (cov > 1.0f) cov = 1.0f;
                uint8_t a = (uint8_t)(cov * 255.0f);
                gfx_draw_pixel(x + dx, y + dy, blend565(bg, color, a));
            }
        }
    }
}

void fill_circle_blend(int cx, int cy, int r, uint16_t color, uint8_t alpha) {
    if (r <= 0) return;
    int r2 = r * r;
    int x0 = cx - r; if (x0 < 0) x0 = 0;
    int x1 = cx + r; if (x1 >= DISPLAY_W) x1 = DISPLAY_W - 1;
    uint16_t row[96];
    for (int dy = -r; dy <= r; dy++) {
        int py = cy + dy;
        if (py < 0 || py >= DISPLAY_H) continue;
        int dx_lim = (int)floorf(sqrtf((float)(r2 - dy * dy)));
        int sx = cx - dx_lim; if (sx < x0) sx = x0;
        int ex = cx + dx_lim; if (ex > x1) ex = x1;
        int sw = ex - sx + 1;
        if (sw <= 0 || sw > 96) continue;
        if (alpha == 255) {
            for (int i = 0; i < sw; i++) row[i] = color;
        } else {
            uint16_t bg = surface_pixel(sx, py);
            uint16_t bc = blend565(bg, color, alpha);
            for (int i = 0; i < sw; i++) row[i] = bc;
        }
        gfx_push_span(sx, py, sw, row);
    }
}

void draw_rounded_bitmap_rgb565(int x, int y, int w, int h, int r, const uint16_t *rgb565_le, int src_w) {
    if (!rgb565_le || w <= 0 || h <= 0) return;
    float cx = x + (w - 1) * 0.5f;
    float cy = y + (h - 1) * 0.5f;
    float hw = (w - 1) * 0.5f;
    float hh = (h - 1) * 0.5f;
    uint16_t *row = s_row;
    int dw = w;
    if (x + dw > DISPLAY_W) dw = DISPLAY_W - x;
    for (int j = 0; j < h; j++) {
        int py = y + j;
        if (py < 0 || py >= DISPLAY_H) continue;
        int sy = (j * src_w) / h;
        uint16_t bg = surface_pixel(x, py);
        for (int i = 0; i < dw; i++) {
            int px = x + i;
            int sx = (i * src_w) / w;
            uint16_t p = rgb565_le[sy * src_w + sx];
            if (i >= r && i < dw - r && j >= r && j < h - r) { row[i] = p; continue; }
            float d = sd_round_rect((float)px - cx, (float)py - cy, hw, hh, (float)r);
            if (d <= -0.5f) row[i] = p;
            else if (d <= 0.6f) {
                float cov = 1.0f - (d + 0.5f) / 1.1f;
                if (cov < 0.0f) cov = 0.0f;
                row[i] = blend565(bg, p, (uint8_t)(cov * 255.0f));
            } else {
                row[i] = bg;
            }
        }
        gfx_push_span(x, py, dw, row);
    }
}

void draw_pin_1bpp_scaled(int x, int y, int dst_w, int dst_h, const uint8_t *src, int src_w, int src_h) {
    if (!src || dst_w <= 0 || dst_h <= 0) return;
    int stride = src_w / 8;
    uint16_t *row = s_row;
    int dw = dst_w;
    if (x + dw > DISPLAY_W) dw = DISPLAY_W - x;
    for (int j = 0; j < dst_h; j++) {
        int py = y + j;
        if (py < 0 || py >= DISPLAY_H) continue;
        int sy = (j * src_h) / dst_h;
        const uint8_t *sr = src + sy * stride;
        for (int i = 0; i < dw; i++) {
            int sx = (i * src_w) / dst_w;
            bool ink = ((sr[sx >> 3] >> (7 - (sx & 7))) & 1) != 0;
            row[i] = ink ? Col::DARK_INK : rgb565(242, 245, 250);
        }
        gfx_push_span(x, py, dw, row);
    }
}

void draw_weather_icon(int cx, int cy, int size, const char *cond, bool is_day) {
    if (!cond) cond = "partly";
    int r = size / 4;
    bool is_clear  = (strstr(cond, "clear") != nullptr || strstr(cond, "sun") != nullptr);
    bool is_rain   = (strstr(cond, "rain") != nullptr || strstr(cond, "shower") != nullptr || strstr(cond, "drizzle") != nullptr);
    bool is_storm  = (strstr(cond, "thunder") != nullptr || strstr(cond, "storm") != nullptr);
    bool is_fog    = (strstr(cond, "fog") != nullptr || strstr(cond, "mist") != nullptr || strstr(cond, "haze") != nullptr);
    bool is_snow   = (strstr(cond, "snow") != nullptr);
    bool is_cloud  = (strstr(cond, "cloud") != nullptr || strstr(cond, "overcast") != nullptr);
    bool is_partly = (strstr(cond, "part") != nullptr);

    if (is_clear || is_partly) {
        int sx = is_partly ? (cx + r / 2) : cx;
        int sy = is_partly ? (cy - r / 2) : cy;
        int sr = is_partly ? (r * 3 / 4) : r;
        if (is_day) {
            fill_circle_blend(sx, sy, sr + 4, Col::AMBER, 45);
            fill_circle_blend(sx, sy, sr, Col::AMBER, 255);
        } else {
            fill_circle_blend(sx, sy, sr, rgb565(220, 228, 242), 255);
            fill_circle_blend(sx + sr / 2, sy - sr / 3, sr * 4 / 5, surface_pixel(sx, sy), 250);
        }
    }
    if (is_cloud || is_partly || is_rain || is_storm || is_snow || (!is_clear && !is_fog)) {
        int oy = (is_rain || is_storm || is_snow) ? (cy - r / 4) : (cy + r / 5);
        uint16_t ccol = is_storm ? rgb565(150, 158, 172) :
                        is_rain  ? rgb565(192, 200, 214) : rgb565(236, 240, 246);
        fill_circle_blend(cx - r * 3 / 4, oy + r / 4, r * 3 / 5, ccol, 245);
        fill_circle_blend(cx, oy - r / 6, r * 4 / 5, ccol, 255);
        fill_circle_blend(cx + r * 3 / 4, oy + r / 4, r * 3 / 5, ccol, 245);
        gfx_fill_rect(cx - r * 3 / 4, oy + r / 4, r * 3 / 2, r * 3 / 5, ccol);
    }
    if (is_rain || is_storm) {
        for (int i = -1; i <= 1; i++) {
            int rx = cx + i * (r * 3 / 4);
            draw_aa_line(rx, cy + r / 2 + 2, rx - 3, cy + r + 5, Col::SKY);
            draw_aa_line(rx + 1, cy + r / 2 + 2, rx - 2, cy + r + 5, Col::SKY);
        }
    }
    if (is_storm) {
        draw_aa_line(cx + 2, cy + r / 4, cx - 3, cy + r * 3 / 4, Col::AMBER);
        draw_aa_line(cx - 3, cy + r * 3 / 4, cx + 3, cy + r * 3 / 4, Col::AMBER);
        draw_aa_line(cx + 3, cy + r * 3 / 4, cx - 2, cy + r + 6, Col::AMBER);
    }
    if (is_snow) {
        for (int i = -1; i <= 1; i++) fill_circle_blend(cx + i * (r * 3 / 4), cy + r - 1, 2, Col::WHITE, 235);
    }
    if (is_fog) {
        for (int i = -1; i <= 1; i++) gfx_fill_rect(cx - r, cy + i * 6, r * 2, 3, rgb565(190, 198, 210));
    }
}

void draw_apps_grid_icon(int cx, int cy, uint16_t color) {
    gfx_fill_rect(cx - 6, cy - 6, 5, 5, color);
    gfx_fill_rect(cx + 1, cy - 6, 5, 5, color);
    gfx_fill_rect(cx - 6, cy + 1, 5, 5, color);
    gfx_fill_rect(cx + 1, cy + 1, 5, 5, color);
}

void draw_chevron_left(int cx, int cy, uint16_t color) {
    draw_aa_line(cx + 3, cy - 6, cx - 3, cy, color);
    draw_aa_line(cx + 4, cy - 6, cx - 2, cy, color);
    draw_aa_line(cx - 3, cy, cx + 3, cy + 6, color);
    draw_aa_line(cx - 2, cy, cx + 4, cy + 6, color);
}

void draw_chevron_right(int cx, int cy, uint16_t color) {
    draw_aa_line(cx - 3, cy - 6, cx + 3, cy, color);
    draw_aa_line(cx - 4, cy - 6, cx + 2, cy, color);
    draw_aa_line(cx + 3, cy, cx - 3, cy + 6, color);
    draw_aa_line(cx + 2, cy, cx - 4, cy + 6, color);
}

// 12 crisp monochrome geometric icons for the full-screen 4x3 Apps grid
void draw_nav_icon(int cx, int cy, int which, uint16_t color) {
    switch (which) {
        case 0: // Home
            draw_aa_line(cx, cy - 8, cx - 9, cy - 1, color);
            draw_aa_line(cx, cy - 8, cx + 9, cy - 1, color);
            draw_aa_line(cx, cy - 7, cx - 8, cy - 1, color);
            draw_aa_line(cx, cy - 7, cx + 8, cy - 1, color);
            gfx_fill_rect(cx - 6, cy - 1, 13, 9, color);
            gfx_fill_rect(cx - 2, cy + 3, 5, 5, Col::SURF_1);
            break;
        case 1: // PC
            gfx_fill_rect(cx - 9, cy - 7, 18, 12, color);
            gfx_fill_rect(cx - 7, cy - 5, 14, 8, Col::SURF_1);
            gfx_fill_rect(cx - 2, cy + 5, 4, 2, color);
            gfx_fill_rect(cx - 5, cy + 7, 10, 2, color);
            break;
        case 2: // Media
            fill_circle_blend(cx - 4, cy + 5, 3, color, 255);
            fill_circle_blend(cx + 5, cy + 3, 3, color, 255);
            gfx_fill_rect(cx - 2, cy - 6, 2, 11, color);
            gfx_fill_rect(cx + 7, cy - 8, 2, 11, color);
            draw_aa_line(cx - 1, cy - 6, cx + 8, cy - 8, color);
            draw_aa_line(cx - 1, cy - 5, cx + 8, cy - 7, color);
            break;
        case 3: // Markets
            gfx_fill_rect(cx - 8, cy + 1, 4, 7, color);
            gfx_fill_rect(cx - 2, cy - 3, 4, 11, color);
            gfx_fill_rect(cx + 4, cy - 8, 4, 16, color);
            break;
        case 4: // Radar
            draw_aa_circle_outline(cx, cy, 9, color, 240);
            draw_aa_circle_outline(cx, cy, 4, color, 160);
            draw_aa_line(cx, cy, cx + 7, cy - 5, color);
            fill_circle_blend(cx, cy, 2, color, 255);
            break;
        case 5: // Weather
            fill_circle_blend(cx + 3, cy - 4, 5, Col::AMBER, 245);
            fill_circle_blend(cx - 4, cy + 2, 4, color, 245);
            fill_circle_blend(cx + 1, cy + 2, 5, color, 255);
            gfx_fill_rect(cx - 6, cy + 2, 10, 5, color);
            break;
        case 6: // Comms
            gfx_fill_rect(cx - 9, cy - 6, 18, 11, color);
            draw_aa_line(cx - 4, cy + 5, cx - 7, cy + 9, color);
            draw_aa_line(cx - 1, cy + 5, cx - 7, cy + 9, color);
            break;
        case 7: // Timer
            draw_aa_circle_outline(cx, cy + 1, 8, color, 255);
            gfx_fill_rect(cx - 1, cy - 4, 2, 5, color);
            gfx_fill_rect(cx, cy, 5, 2, color);
            gfx_fill_rect(cx - 3, cy - 9, 6, 2, color);
            break;
        case 8: // Clipboard
            gfx_fill_rect(cx - 7, cy - 6, 14, 15, color);
            gfx_fill_rect(cx - 4, cy - 8, 8, 4, Col::WHITE);
            gfx_fill_rect(cx - 4, cy - 2, 8, 2, Col::SURF_1);
            gfx_fill_rect(cx - 4, cy + 2, 6, 2, Col::SURF_1);
            break;
        case 9: // Pinned
            fill_circle_blend(cx, cy - 3, 5, color, 255);
            gfx_fill_rect(cx - 1, cy + 2, 3, 7, color);
            break;
        case 10: // Settings
            gfx_fill_rect(cx - 9, cy - 4, 18, 2, color);
            fill_circle_blend(cx - 3, cy - 3, 3, Col::WHITE, 255);
            gfx_fill_rect(cx - 9, cy + 3, 18, 2, color);
            fill_circle_blend(cx + 4, cy + 4, 3, Col::WHITE, 255);
            break;
        default: // Sync
            draw_aa_circle_outline(cx, cy, 8, color, 240);
            draw_aa_line(cx + 5, cy - 6, cx + 8, cy - 2, color);
            draw_aa_line(cx + 8, cy - 2, cx + 3, cy - 1, color);
            draw_aa_line(cx - 5, cy + 6, cx - 8, cy + 2, color);
            draw_aa_line(cx - 8, cy + 2, cx - 3, cy + 1, color);
            break;
    }
}

void draw_media_glyph(int cx, int cy, int which, uint16_t color) {
    if (which == 0) { // Prev
        gfx_fill_rect(cx - 8, cy - 7, 3, 15, color);
        for (int i = 0; i < 10; i++) {
            int hh = i + 2;
            if (hh > 14) hh = 14;
            gfx_fill_rect(cx - 3 + i, cy - hh / 2, 1, hh, color);
        }
    } else if (which == 1) { // Play
        for (int i = 0; i < 14; i++) {
            int hh = 14 - i;
            gfx_fill_rect(cx - 5 + i, cy - hh / 2, 1, hh, color);
        }
    } else if (which == 2) { // Pause
        gfx_fill_rect(cx - 6, cy - 7, 4, 15, color);
        gfx_fill_rect(cx + 2, cy - 7, 4, 15, color);
    } else { // Next
        for (int i = 0; i < 10; i++) {
            int hh = 12 - i;
            if (hh < 2) hh = 2;
            gfx_fill_rect(cx - 6 + i, cy - hh / 2, 1, hh, color);
        }
        gfx_fill_rect(cx + 5, cy - 7, 3, 15, color);
    }
}

void text_fit(int x, int y, int max_w, const char *txt, UiFont font, uint16_t fg, UiAlign align) {
    if (!txt || !txt[0] || max_w <= 4) return;
    if (gfx_text_width(txt, font) <= max_w) {
        gfx_draw_text_raw(x, y, txt, font, fg, align);
        return;
    }
    char buf[128];
    size_t len = strlen(txt);
    if (len >= sizeof(buf)) len = sizeof(buf) - 1;
    memcpy(buf, txt, len);
    buf[len] = '\0';
    while (len > 1) {
        len--;
        buf[len] = '\0';
        char tmp[132];
        size_t cl = len;
        if (cl > sizeof(tmp) - 3) cl = sizeof(tmp) - 3;
        memcpy(tmp, buf, cl);
        tmp[cl] = '.'; tmp[cl + 1] = '.'; tmp[cl + 2] = '\0';
        if (gfx_text_width(tmp, font) <= max_w) {
            gfx_draw_text_raw(x, y, tmp, font, fg, align);
            return;
        }
    }
    gfx_draw_text_raw(x, y, ".", font, fg, align);
}

void text_wrap(int x, int y, int max_w, int max_lines, int line_h, const char *txt, UiFont font, uint16_t fg) {
    if (!txt || !txt[0] || max_lines <= 0) return;
    const char *p = txt;
    int line = 0;
    char out[128];
    while (*p && line < max_lines) {
        while (*p == ' ') p++;
        if (!*p) break;
        size_t out_len = 0;
        const char *last_good = p;
        size_t last_good_len = 0;
        const char *q = p;
        while (*q) {
            if (out_len + 1 >= sizeof(out)) break;
            out[out_len++] = *q;
            out[out_len] = '\0';
            if (*q == ' ' || *(q + 1) == '\0') {
                if (gfx_text_width(out, font) <= max_w) {
                    last_good = q + 1;
                    last_good_len = out_len;
                } else {
                    break;
                }
            }
            if (gfx_text_width(out, font) > max_w && last_good_len > 0) break;
            q++;
        }
        if (last_good_len == 0) {
            size_t k = 0;
            while (p[k] && k + 1 < sizeof(out)) {
                out[k] = p[k];
                out[k + 1] = '\0';
                if (gfx_text_width(out, font) > max_w && k > 0) { out[k] = '\0'; break; }
                k++;
            }
            gfx_draw_text_raw(x, y + line * line_h, out, font, fg, UA_LEFT);
            p += k;
        } else {
            out[last_good_len] = '\0';
            while (last_good_len > 0 && out[last_good_len - 1] == ' ') out[--last_good_len] = '\0';
            if (line == max_lines - 1 && *last_good != '\0' && last_good_len + 2 < sizeof(out)) {
                out[last_good_len] = '.';
                out[last_good_len + 1] = '.';
                out[last_good_len + 2] = '\0';
            }
            gfx_draw_text_raw(x, y + line * line_h, out, font, fg, UA_LEFT);
            p = last_good;
        }
        line++;
    }
}
