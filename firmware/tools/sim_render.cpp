// Host simulator: compiles the EXACT src/ui/glass_gfx.cpp, src/ui/ui_screens.cpp,
// and src/ui/smooth_fonts.h so PNG previews match the physical ST7796 pixel-for-pixel.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <stdint.h>

#include "cyd_config.h"
#include "app_state.h"
#include "ui/ui_gfx_backend.h"
#include "ui/glass_gfx.h"
#include "ui/ui_screens.h"
#include "ui/smooth_fonts.h"

// Define globals expected by ui_screens.cpp
uint16_t g_album_art[ART_SIZE * ART_SIZE];
uint8_t  g_pin_thumb[PIN_THUMB_BYTES];
volatile bool g_album_art_ready = true;
volatile bool g_pin_thumb_ready = true;
volatile uint8_t g_active_page = PAGE_HOME;
volatile bool g_portal_requested = false;
AppState g_app_state{};

static uint16_t s_fb[DISPLAY_W * DISPLAY_H];

static const SmoothFont *pick_smooth(UiFont f) {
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
    for (uint16_t i = 0; i < sf->count; i++) {
        if (sf->glyphs[i].cp == cp) return &sf->glyphs[i];
    }
    return nullptr;
}

static void init_fonts(void) {}

// Implement ui_gfx_backend.h
void gfx_begin_bus(void) {}
void gfx_end_bus(void) {}

void gfx_push_span(int x, int y, int w, const uint16_t *pixels) {
    if (y < 0 || y >= DISPLAY_H || w <= 0 || !pixels) return;
    if (x < 0) { pixels -= x; w += x; x = 0; }
    if (x + w > DISPLAY_W) w = DISPLAY_W - x;
    if (w <= 0) return;
    memcpy(&s_fb[y * DISPLAY_W + x], pixels, (size_t)w * sizeof(uint16_t));
}

void gfx_push_rect(int x, int y, int w, int h, const uint16_t *pixels) {
    for (int j = 0; j < h; j++) gfx_push_span(x, y + j, w, pixels + j * w);
}

void gfx_draw_pixel(int x, int y, uint16_t c) {
    if (x < 0 || x >= DISPLAY_W || y < 0 || y >= DISPLAY_H) return;
    s_fb[y * DISPLAY_W + x] = c;
}

void gfx_fill_rect(int x, int y, int w, int h, uint16_t c) {
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > DISPLAY_W) w = DISPLAY_W - x;
    if (y + h > DISPLAY_H) h = DISPLAY_H - y;
    for (int py = y; py < y + h; py++) {
        uint16_t *row = &s_fb[py * DISPLAY_W + x];
        for (int i = 0; i < w; i++) row[i] = c;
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
    if (!txt || !txt[0]) return 0;
    const SmoothFont *sf = pick_smooth(font);
    int w = 0;
    for (const char *p = txt; *p; p++) {
        const SmoothGlyph *g = find_glyph(sf, (uint8_t)*p);
        w += g ? (int)g->adv : (int)(sf->line_h / 2);
    }
    return w;
}

int gfx_text_height(UiFont font) {
    return (int)pick_smooth(font)->line_h;
}

void gfx_draw_text_raw(int x, int y, const char *txt, UiFont font, uint16_t fg, UiAlign align) {
    if (!txt || !txt[0]) return;
    const SmoothFont *sf = pick_smooth(font);
    int total_w = gfx_text_width(txt, font);
    int cx = x;
    if (align == UA_CENTER) cx -= total_w / 2;
    else if (align == UA_RIGHT) cx -= total_w;

    for (const char *p = txt; *p; p++) {
        const SmoothGlyph *g = find_glyph(sf, (uint8_t)*p);
        if (!g) { cx += sf->line_h / 2; continue; }
        int gx = cx + g->xoff;
        int gy = y + g->yoff;
        uint32_t px_idx = 0;
        for (int r = 0; r < g->h; r++) {
            int py = gy + r;
            for (int c = 0; c < g->w; c++, px_idx++) {
                if (py < 0 || py >= DISPLAY_H) continue;
                int px_i = gx + c;
                if (px_i < 0 || px_i >= DISPLAY_W) continue;
                uint8_t packed = sf->data[g->off + (px_idx >> 1)];
                uint8_t a4 = (px_idx & 1) ? (packed & 0x0F) : ((packed >> 4) & 0x0F);
                if (a4 > 0) {
                    uint16_t &dst = s_fb[py * DISPLAY_W + px_i];
                    dst = (a4 == 15) ? fg : blend565(dst, fg, (uint8_t)(a4 * 17u));
                }
            }
        }
        cx += g->adv;
    }
}

static void save_ppm(const char *path) {
    FILE *f = fopen(path, "wb");
    if (!f) return;
    fprintf(f, "P6\n%d %d\n255\n", DISPLAY_W, DISPLAY_H);
    for (int i = 0; i < DISPLAY_W * DISPLAY_H; i++) {
        uint16_t c = s_fb[i];
        uint8_t r = (uint8_t)(((c >> 11) & 0x1F) * 255 / 31);
        uint8_t g = (uint8_t)(((c >> 5) & 0x3F) * 255 / 63);
        uint8_t b = (uint8_t)((c & 0x1F) * 255 / 31);
        fputc(r, f); fputc(g, f); fputc(b, f);
    }
    fclose(f);
}

static void gen_sample_art(void) {
    for (int y = 0; y < ART_SIZE; y++) {
        for (int x = 0; x < ART_SIZE; x++) {
            float fx = (float)x / ART_SIZE;
            float fy = (float)y / ART_SIZE;
            float fr = 28.0f + 185.0f * fy + 38.0f * sinf(fx * 4.5f);
            float fg = 16.0f + 70.0f * (1.0f - fx) + 55.0f * fy;
            float fb = 95.0f + 145.0f * fx;
            float dx = fx - 0.5f, dy = fy - 0.45f;
            float d = sqrtf(dx * dx + dy * dy);
            if (d < 0.24f) {
                float glow = 1.0f - d / 0.24f;
                fr += 165.0f * glow;
                fg += 115.0f * glow;
            }
            if (fr > 255.0f) fr = 255.0f;
            if (fr < 0.0f) fr = 0.0f;
            if (fg > 255.0f) fg = 255.0f;
            if (fb > 255.0f) fb = 255.0f;
            g_album_art[y * ART_SIZE + x] = rgb565((uint8_t)fr, (uint8_t)fg, (uint8_t)fb);
        }
    }
}

static void seed_state(AppState &st) {
    memset(&st, 0, sizeof(st));
    st.wifi_up = true;
    st.hub_online = true;
    st.wifi_rssi = -54;
    strcpy(st.ip_str, "192.0.2.10");
    strcpy(st.clock_s, "13:20");
    strcpy(st.date_s, "Sat, 26 Dec");
    strcpy(st.place, "Sample City");
    strcpy(st.wind_unit, "km/h");
    st.clock_24h = 1;

    st.has_weather = true;
    st.temp = 29; st.feels = 31; st.hum = 68; st.wind = 14; st.uv_idx = 6; st.is_day = 1;
    strcpy(st.cond, "partly"); strcpy(st.desc, "Partly cloudy");
    strcpy(st.sunrise, "07:10"); strcpy(st.sunset, "18:08");
    st.has_air = true; st.pm25 = 46; strcpy(st.air_desc, "Moderate");
    st.ndays = 4;
    auto set_day = [&](int i, const char *l, const char *c, int16_t lo, int16_t hi, uint8_t rn) {
        strcpy(st.days[i].label, l); strcpy(st.days[i].cond, c);
        st.days[i].lo = lo; st.days[i].hi = hi; st.days[i].rain = rn;
    };
    set_day(0, "Sun", "clear",  23, 31, 10);
    set_day(1, "Mon", "partly", 24, 32, 20);
    set_day(2, "Tue", "rain",   22, 28, 75);
    set_day(3, "Wed", "cloudy", 23, 29, 30);

    auto set_q = [](StockQuote &q, const char *nm, const char *sym, float v, float chg, float pct, const int8_t sp[14]) {
        strcpy(q.name, nm); strcpy(q.sym, sym); q.value = v; q.chg = chg; q.pct = pct;
        memcpy(q.spark, sp, 14); q.nspark = 14;
    };
    strcpy(st.mkt_state, "CLOSED");
    st.nidx = 2;
    const int8_t s0[14] = {30,32,31,34,36,35,38,40,39,43,45,44,47,49};
    const int8_t s1[14] = {60,58,59,57,55,56,54,53,55,52,51,52,50,49};
    set_q(st.idx[0], "INDEX A", "^IDXA",  24812.35f, 104.2f,  0.42f, s0);
    set_q(st.idx[1], "INDEX B", "^IDXB",  81542.80f, -92.4f, -0.11f, s1);

    st.nwin = 5;
    const int8_t w0[14] = {20,22,25,24,28,31,30,33,36,39,38,42,45,48};
    const int8_t w1[14] = {28,29,27,30,31,33,34,32,35,36,37,39,40,41};
    const int8_t w2[14] = {30,32,31,33,35,34,36,38,37,39,41,40,42,44};
    const int8_t w3[14] = {40,41,40,42,41,43,44,43,45,46,45,47,48,49};
    const int8_t w4[14] = {35,36,35,37,38,37,39,38,40,41,40,42,43,43};
    set_q(st.win[0], "DEMO",  "DEMO.EX",  942.5f, 24.1f, 2.62f, w0);
    set_q(st.win[1], "ACME",  "ACME.EX", 1894.2f, 34.0f, 1.83f, w1);
    set_q(st.win[2], "NOVA",  "NOVA.EX", 4218.0f, 61.5f, 1.48f, w2);
    set_q(st.win[3], "APEX",  "APEX.EX", 1284.5f, 14.2f, 1.12f, w3);
    set_q(st.win[4], "CORV",  "CORV.EX", 1622.1f, 15.6f, 0.97f, w4);

    st.nlose = 3;
    const int8_t l0[14] = {60,59,57,58,56,54,55,53,51,50,51,49,47,46};
    const int8_t l1[14] = {55,54,54,53,52,53,51,50,51,49,48,49,47,46};
    const int8_t l2[14] = {52,51,52,50,49,50,48,49,47,48,46,47,45,45};
    set_q(st.lose[0], "KITE",  "KITE.EX", 1742.0f, -21.5f, -1.22f, l0);
    set_q(st.lose[1], "ZETA",  "ZETA.EX",  476.3f,  -4.1f, -0.85f, l1);
    set_q(st.lose[2], "LUMEN", "LUMEN.EX", 298.6f,  -1.9f, -0.63f, l2);

    st.detail.valid = true; st.detail.range = 1;
    strcpy(st.detail.name, "Demo Corp"); strcpy(st.detail.sym, "DEMO.EX");
    st.detail.price = 942.50f; st.detail.prev_close = 918.40f; st.detail.open = 921.0f;
    st.detail.high = 948.0f; st.detail.low = 919.2f; st.detail.chg = 24.10f; st.detail.pct = 2.62f;
    st.detail.vol = 12800000.0f; st.detail.range_lo = 720.0f; st.detail.range_hi = 1140.0f;
    st.detail.prev_pt = 26;
    const uint8_t dpts[24] = {28,32,29,35,38,42,39,45,48,46,52,56,54,60,64,61,68,72,70,76,82,80,86,90};
    memcpy(st.detail.pts, dpts, 24); st.detail.npts = 24;
    strcpy(st.detail.labels[0], "Mon"); strcpy(st.detail.labels[1], "Wed"); strcpy(st.detail.labels[2], "Fri");

    auto set_news = [&](int i, const char *src, const char *age, const char *ti, const char *sum) {
        strcpy(st.news[i].source, src); strcpy(st.news[i].age, age);
        strcpy(st.news[i].title, ti); strcpy(st.news[i].summary, sum);
    };
    st.nnews = 4;
    set_news(0, "Wire",     "18m", "Auto shares rally on Q4 EV demand", "Sample headline body text showing multi-line wrapping inside the news reader card.");
    set_news(1, "Finance",  "42m", "Central bank holds policy rate steady", "Rates remained unchanged while inflation forecasts eased for early next year.");
    set_news(2, "Hardware", "1h",  "Low-cost SPI displays drive desk builds", "Compact ESP32 boards continue replacing heavy secondary monitors with deterministic RTOS UIs.");
    set_news(3, "Tech",     "2h",  "Chip supply tightens on mobile demand", "Foundries report higher utilization for 4nm mobile graphics parts heading into Q1.");

    auto set_ac = [&](int i, const char *cs, const char *tp, const char *sq, const char *o, const char *d, float dist, int16_t brg, int16_t trk, int32_t alt, int16_t spd, int16_t vs, uint8_t prog) {
        Aircraft &a = st.aircraft[i];
        strcpy(a.callsign, cs); strcpy(a.typ, tp); strcpy(a.squawk, sq);
        strcpy(a.origin, o); strcpy(a.dest, d);
        a.dist = dist; a.bearing = brg; a.track = trk; a.alt = alt; a.spd = spd; a.vs = vs; a.prog = prog;
    };
    st.radar_valid = true; st.naircraft = 5;
    set_ac(0, "DEMO101", "A20N", "1200", "AAA", "BBB", 12.4f,  35,  12, 14500, 342, 1200, 22);
    set_ac(1, "SIM204",  "B788", "2300", "AAA", "CCC", 24.8f, 295, 290, 28000, 468,  400, 15);
    set_ac(2, "TST309",  "A21N", "3400", "DDD", "AAA", 31.2f, 155, 330,  9200, 278, -900, 88);
    set_ac(3, "ARC412",  "A359", "4500", "AAA", "EEE", 42.1f, 260, 272, 34000, 495,    0, 34);
    set_ac(4, "FLT518",  "B38M", "5600", "FFF", "AAA", 18.6f, 190,  15,  5800, 220, -600, 92);

    auto set_cal = [](CalEntry &c, const char *tm, const char *ti, bool on) {
        strcpy(c.time, tm); strcpy(c.title, ti); c.online = on;
    };
    st.ncal = 3;
    set_cal(st.cal[0], "15:00", "Firmware review", true);
    set_cal(st.cal[1], "17:30", "Gym session", false);
    set_cal(st.cal[2], "20:00", "Family dinner", false);

    st.teams_conn = true;
    st.nmeets = 3;
    set_cal(st.meets[0], "15:00", "Firmware review", true);
    set_cal(st.meets[1], "16:15", "Hardware pinout sync", true);
    set_cal(st.meets[2], "18:00", "Sprint wrap-up", false);

    auto set_task = [](TaskEntry &t, const char *k, const char *ti, const char *d) {
        strcpy(t.kind, k); strcpy(t.title, ti); strcpy(t.due, d);
    };
    st.ntasks = 3;
    set_task(st.tasks[0], "ASSIGN", "Finalize ST7796 driver", "Today");
    set_task(st.tasks[1], "TODO",   "Flash CYD production",   "Tomorrow");
    set_task(st.tasks[2], "TODO",   "Backup NVS config",      "Mon");

    auto set_notif = [](NotifEntry &n, const char *id, const char *app, const char *ti, const char *b, const char *age, bool c) {
        strcpy(n.id, id); strcpy(n.app, app); strcpy(n.title, ti); strcpy(n.body, b); strcpy(n.age, age); n.is_call = c;
    };
    st.nnotifs = 3; st.notif_cnt = 3;
    set_notif(st.notifs[0], "1", "Teams",  "Alex Rivera", "Uploaded updated PCB notes", "4m",  false);
    set_notif(st.notifs[1], "2", "GitHub", "CI Build",    "kt3hub release passed",      "19m", false);
    set_notif(st.notifs[2], "3", "Mail",   "Delivery",    "Package arrives today",      "1h",  false);

    st.has_pc = true;
    strcpy(st.gpu_name, "Demo GPU | 8 GB");
    st.gpu_temp = 61; st.gpu_load = 72; st.gpu_mem_used = 5.8f; st.gpu_mem_total = 8.0f;
    st.gpu_power = 64; st.gpu_clock = 2490; st.gpu_fan = 48;
    strcpy(st.cpu_name, "Demo CPU");
    st.cpu_load = 34; st.cpu_temp = 68; st.cpu_cores = 8; st.cpu_threads = 16;
    st.ram_used = 14.2f; st.ram_total = 24.0f; st.ram_pct = 59;
    st.fps = 118; st.fps_low = 94; st.latency = 11.0f; st.frame_ms = 8.5f;
    st.battery = 92; st.ac = 1; st.disk_pct = 61; strcpy(st.uptime, "3d 4h");
    st.net_rx_mbps = 42.6f; st.net_tx_mbps = 4.2f; strcpy(st.top_proc, "app.exe");
    st.pc_bright = 75;
    strcpy(st.pc_power_plan, "Balanced");
    strcpy(st.pc_audio_dev, "Headphones");

    st.music_valid = true;
    strcpy(st.m_state, "playing");
    strcpy(st.m_title, "Night Drive");
    strcpy(st.m_artist, "Demo Artist");
    strcpy(st.m_album, "Sample Album");
    strcpy(st.m_app, "Media");
    st.m_pos = 104; st.m_dur = 243; st.m_vol = 64;

    st.timer_preset = 25 * 60; st.timer_left = 18 * 60 + 42; st.timer_running = true;

    st.nclip = 3; st.sel_clip = 0;
    strcpy(st.clips[0], "http://192.0.2.10:8766/");
    strcpy(st.clips[1], "pio run -t upload --upload-port COMx");
    strcpy(st.clips[2], "https://github.com/witnessmenow/ESP32-Cheap-Yellow-Display");

    st.have_pin = true; st.pin_is_img = false;
    strcpy(st.pin_note, "ESP32-3248S035R Pinout: SCLK=14 MOSI=13 MISO=12 LCD_CS=15 DC=2 BL=27 TOUCH_CS=33 IRQ=36. Keep GPIO 26 LOW to silence amp.");
}

int main(void) {
    init_fonts();
    gen_sample_art();
    AppState st;
    seed_state(st);
    UiLocal loc{};
    loc.brightness = 85;
    loc.free_heap = 148 * 1024;
    loc.largest_block = 108 * 1024;
    loc.uptime_s = 1245;
    loc.reset_reason = "Power-On";
    loc.crash_count = 0;

    struct Shot { const char *name; DeskPage page; int deck; int comms; bool losers; bool news; bool call; bool toast; bool cold; bool idle_music; };
    Shot shots[] = {
        {"home",         PAGE_HOME,         0, 0, false, false, false, false, false, false},
        {"home_pc",      PAGE_HOME,         0, 0, false, false, false, false, false, true},
        {"home_cold",    PAGE_HOME,         0, 0, false, false, false, false, true,  false},
        {"markets",      PAGE_MARKETS,      0, 0, false, false, false, false, false, false},
        {"markets_news", PAGE_MARKETS,      0, 0, false, true,  false, false, false, false},
        {"news_reader",  PAGE_NEWS_READER,  0, 0, false, false, false, false, false, false},
        {"stock_detail", PAGE_STOCK_DETAIL, 0, 0, false, false, false, false, false, false},
        {"radar",        PAGE_RADAR,        0, 0, false, false, false, false, false, false},
        {"weather",      PAGE_WEATHER,      0, 0, false, false, false, false, false, false},
        {"music",        PAGE_MUSIC,        0, 0, false, false, false, false, false, false},
        {"pc_live",      PAGE_PC,           0, 0, false, false, false, false, false, false},
        {"pc_deck",      PAGE_PC,           1, 0, false, false, false, false, false, false},
        {"more",         PAGE_MORE,         0, 0, false, false, false, false, false, false},
        {"comms_meets",  PAGE_COMMS,        0, 0, false, false, false, false, false, false},
        {"comms_alerts", PAGE_COMMS,        0, 2, false, false, false, false, false, false},
        {"timer",        PAGE_TIMER,        0, 0, false, false, false, false, false, false},
        {"clip_qr",      PAGE_CLIP,         0, 0, false, false, false, false, false, false},
        {"pin",          PAGE_PIN,          0, 0, false, false, false, false, false, false},
        {"settings",     PAGE_SETTINGS,     0, 0, false, false, false, false, false, false},
        {"standby",      PAGE_STANDBY,      0, 0, false, false, false, false, false, false},
        {"portal",       PAGE_SETUP_PORTAL, 0, 0, false, false, false, false, false, false},
        {"calibrate",    PAGE_CALIBRATE,    0, 0, false, false, false, false, false, false},
        {"call_popup",   PAGE_HOME,         0, 0, false, false, true,  false, false, false},
        {"job_toast",    PAGE_PC,           0, 0, false, false, false, true,  false, false},
    };

    for (const auto &sh : shots) {
        AppState cur = st;
        if (sh.cold) {
            memset(&cur, 0, sizeof(cur));
            strcpy(cur.hub_err, "Hub unreachable");
        }
        if (sh.idle_music) {
            cur.m_state[0] = '\0';
            cur.m_title[0] = '\0';
        }
        if (sh.call) {
            cur.call_active = true;
            strcpy(cur.call_id, "c1");
            strcpy(cur.call_app, "Microsoft Teams");
            strcpy(cur.call_caller, "Alex Rivera");
            strcpy(cur.call_status, "ringing");
        }
        if (sh.toast) {
            strcpy(cur.job_banner, "Render finished");
        }
        loc.page = sh.page;
        loc.prev_page = PAGE_HOME;
        loc.pc_deck_mode = (uint8_t)sh.deck;
        loc.comms_tab = (uint8_t)sh.comms;
        loc.markets_losers = sh.losers;
        loc.markets_news_mode = sh.news;
        loc.cal_step = 2;

        g_album_art_ready = !sh.cold;
        ui_render_page(cur, loc);
        char path[128];
        snprintf(path, sizeof(path), "previews/%s.ppm", sh.name);
        save_ppm(path);
        printf("Rendered %s\n", path);
    }
    return 0;
}
