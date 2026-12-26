#include "net_task.h"
#include "http_parser.h"
#include "usb_link.h"
#include "portal.h"
#include "cyd_config.h"
#include "app_state.h"
#include "board/board_hal.h"
#include "board/settings_store.h"

#if defined(ESP_PLATFORM) || defined(ARDUINO)
#include <Arduino.h>
#include <WiFi.h>
#include <esp_task_wdt.h>
#include <esp_random.h>
#include <string.h>
#include <stdio.h>
#include <ctype.h>

static DeviceSettings s_cfg;
static bool s_using_fallback = false;
static uint8_t s_consec_fails = 0;
static uint32_t s_hub_backoff_ms = 0;
static uint32_t s_next_hub_try_ms = 0;
static uint32_t s_last_primary_probe_ms = 0;

static char s_etag_state[24] = {0};
static char s_etag_pc[24]    = {0};
static char s_last_art_key[28] = {0};
static int32_t s_last_pin_rev = -1;

static volatile bool s_wifi_connected = false;
static uint32_t s_last_wifi_try_ms = 0;
static uint32_t s_wifi_backoff_ms = 2000u;

static const char *active_host(void) {
    if (s_using_fallback && s_cfg.hub_fallback[0]) return s_cfg.hub_fallback;
    return s_cfg.hub_host;
}

static uint32_t jitter_ms(uint32_t base_ms) {
    uint32_t j = (esp_random() % (base_ms / 4u + 1u));
    return base_ms + j;
}

// Strip CR/LF/control chars from NVS-supplied headers to prevent header injection
static void sanitize_hdr_val(char *dst, size_t n, const char *src) {
    size_t i = 0;
    for (size_t s = 0; src && src[s] && i + 1 < n; s++) {
        unsigned char c = (unsigned char)src[s];
        if (c >= 0x20 && c < 0x7F) dst[i++] = (char)c;
    }
    dst[i] = '\0';
}

// Strict RFC 3986 URL encoder (critical for ^NSEI, ^BSESN, symbols with special chars)
static void url_encode(char *dst, size_t n, const char *src) {
    static const char kHex[] = "0123456789ABCDEF";
    size_t i = 0;
    for (size_t s = 0; src && src[s] && i + 1 < n; s++) {
        unsigned char c = (unsigned char)src[s];
        if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') {
            dst[i++] = (char)c;
        } else if (i + 3 < n) {
            dst[i++] = '%';
            dst[i++] = kHex[(c >> 4) & 0x0F];
            dst[i++] = kHex[c & 0x0F];
        } else {
            break;
        }
    }
    dst[i] = '\0';
}

static void on_wifi_event(WiFiEvent_t ev) {
    if (ev == ARDUINO_EVENT_WIFI_STA_GOT_IP) {
        s_wifi_connected = true;
        s_wifi_backoff_ms = 2000u;
    } else if (ev == ARDUINO_EVENT_WIFI_STA_DISCONNECTED) {
        s_wifi_connected = false;
    }
}

// Line reader with BOTH overall deadline AND per-read idle stall timeout
static bool read_line_cr(WiFiClient &cli, char *buf, size_t maxn, uint32_t deadline_ms) {
    size_t len = 0;
    uint32_t last_byte_ms = millis();
    while (millis() < deadline_ms) {
        if (!cli.connected() && !cli.available()) break;
        if (!cli.available()) {
            if (millis() - last_byte_ms > 1200u) break; // stalled socket guard
            vTaskDelay(pdMS_TO_TICKS(2));
            continue;
        }
        int c = cli.read();
        if (c < 0) continue;
        last_byte_ms = millis();
        if (c == '\n') {
            if (len > 0 && buf[len - 1] == '\r') len--;
            buf[len] = '\0';
            return true;
        }
        if (len + 1 < maxn) buf[len++] = (char)c;
    }
    buf[len] = '\0';
    return len > 0;
}

struct HttpResp {
    int status;
    int32_t content_len;
    char etag[24];
};

static bool http_open(WiFiClient &cli, const char *method, const char *path,
                      const char *inm, HttpResp &resp) {
    resp.status = 0;
    resp.content_len = -1;
    resp.etag[0] = '\0';

    if (!s_wifi_connected || WiFi.status() != WL_CONNECTED) return false;
    const char *host = active_host();
    if (!host || !host[0]) return false;

    cli.setNoDelay(true);
    cli.setTimeout(2);
    if (!cli.connect(host, s_cfg.hub_port, 2200)) {
        return false;
    }

    char clean_tok[68], clean_host[48];
    sanitize_hdr_val(clean_tok, sizeof(clean_tok), s_cfg.hub_token);
    sanitize_hdr_val(clean_host, sizeof(clean_host), host);

    char hdr[420];
    int n = snprintf(hdr, sizeof(hdr),
        "%s %s HTTP/1.0\r\n"
        "Host: %s:%u\r\n"
        "X-Kt3-Token: %s\r\n"
        "%s%s%s"
        "Connection: close\r\n\r\n",
        method, path, clean_host, (unsigned)s_cfg.hub_port, clean_tok,
        (inm && inm[0]) ? "If-None-Match: " : "",
        (inm && inm[0]) ? inm : "",
        (inm && inm[0]) ? "\r\n" : "");
    if (n <= 0 || n >= (int)sizeof(hdr)) { cli.stop(); return false; }

    size_t sent = cli.write((const uint8_t *)hdr, (size_t)n);
    if (sent != (size_t)n) { cli.stop(); return false; }

    char line[200];
    uint32_t dl = millis() + HTTP_TIMEOUT_MS;
    if (!read_line_cr(cli, line, sizeof(line), dl)) { cli.stop(); return false; }
    if (strncmp(line, "HTTP/", 5) == 0) {
        const char *sp = strchr(line, ' ');
        if (sp) resp.status = atoi(sp + 1);
    }
    int hdr_lines = 0;
    while (hdr_lines++ < 24 && read_line_cr(cli, line, sizeof(line), dl)) {
        if (line[0] == '\0') break;
        if (strncasecmp(line, "Content-Length:", 15) == 0) {
            long cl = strtol(line + 15, nullptr, 10);
            if (cl >= 0 && cl <= 131072L) resp.content_len = (int32_t)cl;
        } else if (strncasecmp(line, "ETag:", 5) == 0) {
            const char *v = line + 5;
            while (*v == ' ' || *v == '\t') v++;
            sanitize_hdr_val(resp.etag, sizeof(resp.etag), v);
        }
    }
    return resp.status > 0;
}

static void mark_hub_ok(void) {
    s_consec_fails = 0;
    s_hub_backoff_ms = 0;
    s_next_hub_try_ms = 0;
    if (xSemaphoreTake(g_state_mutex, pdMS_TO_TICKS(50)) == pdTRUE) {
        g_app_state.hub_online = true;
        g_app_state.use_fallback = s_using_fallback;
        g_app_state.last_hub_ok_ms = millis();
        g_app_state.hub_err[0] = '\0';
        xSemaphoreGive(g_state_mutex);
    }
}

static void mark_hub_fail(const char *msg) {
    if (s_consec_fails < 20) s_consec_fails++;
    // Sticky failover: switch to fallback only after 2 consecutive failures (prevents flapping)
    if (s_consec_fails >= 2 && s_cfg.hub_fallback[0]) {
        s_using_fallback = !s_using_fallback;
        s_consec_fails = 0;
        s_etag_state[0] = '\0';
        s_etag_pc[0] = '\0';
    }
    s_hub_backoff_ms = (s_hub_backoff_ms == 0) ? 1000u : (s_hub_backoff_ms * 2u);
    if (s_hub_backoff_ms > 15000u) s_hub_backoff_ms = 15000u;
    s_next_hub_try_ms = millis() + jitter_ms(s_hub_backoff_ms);

    if (xSemaphoreTake(g_state_mutex, pdMS_TO_TICKS(50)) == pdTRUE) {
        g_app_state.hub_online = false;
        g_app_state.use_fallback = s_using_fallback;
        size_t i = 0;
        while (msg && msg[i] && i + 1 < sizeof(g_app_state.hub_err)) {
            g_app_state.hub_err[i] = msg[i];
            i++;
        }
        g_app_state.hub_err[i] = '\0';
        g_app_state.state_rev++;
        xSemaphoreGive(g_state_mutex);
    }
}

static bool http_post_simple(const char *path) {
    WiFiClient cli;
    HttpResp r;
    bool ok = http_open(cli, "POST", path, nullptr, r);
    cli.stop();
    if (ok && r.status == 200) { mark_hub_ok(); return true; }
    if (!ok) mark_hub_fail("Hub unreachable");
    else if (r.status == 403) mark_hub_fail("Auth 403 (token)");
    return false;
}

// Single shared scratch state for single-threaded net_task (saves ~60 KB DRAM!)
static AppState s_scratch;

static bool fetch_state(bool pc_view) {
    WiFiClient cli;
    HttpResp r;
    const char *path = pc_view ? "/state?view=pc" : "/state";
    if (!http_open(cli, "GET", path, s_etag_state, r)) {
        cli.stop();
        mark_hub_fail("Hub unreachable");
        return false;
    }
    if (r.status == 304) { cli.stop(); mark_hub_ok(); return true; }
    if (r.status == 403) { cli.stop(); mark_hub_fail("Auth 403 (token)"); return false; }
    if (r.status != 200) { cli.stop(); mark_hub_fail("Hub HTTP error"); return false; }
    if (r.etag[0]) sanitize_hdr_val(s_etag_state, sizeof(s_etag_state), r.etag);

    if (xSemaphoreTake(g_state_mutex, pdMS_TO_TICKS(100)) != pdTRUE) { cli.stop(); return false; }
    s_scratch = g_app_state;
    xSemaphoreGive(g_state_mutex);

    AppState &tmp = s_scratch;

    tmp.ndays = 0; tmp.nidx = 0; tmp.nstk = 0; tmp.nwin = 0; tmp.nlose = 0; tmp.ncal = 0;
    char line[320];
    uint32_t dl = millis() + HTTP_TIMEOUT_MS + 1000u;
    int lines = 0;
    while (lines < 256 && read_line_cr(cli, line, sizeof(line), dl)) {
        if (line[0]) { parse_state_line(tmp, line); lines++; }
    }
    cli.stop();
    if (lines == 0) { mark_hub_fail("Empty response"); return false; }

    tmp.hub_online = true;
    tmp.use_fallback = s_using_fallback;
    tmp.last_hub_ok_ms = millis();
    tmp.hub_err[0] = '\0';
    tmp.state_rev++;

    if (xSemaphoreTake(g_state_mutex, pdMS_TO_TICKS(100)) == pdTRUE) {
        tmp.detail = g_app_state.detail;
        memcpy(tmp.news, g_app_state.news, sizeof(tmp.news));
        tmp.nnews = g_app_state.nnews;
        tmp.news_cat = g_app_state.news_cat;
        tmp.news_loading = g_app_state.news_loading;
        tmp.news_failed = g_app_state.news_failed;
        memcpy(tmp.aircraft, g_app_state.aircraft, sizeof(tmp.aircraft));
        tmp.naircraft = g_app_state.naircraft;
        tmp.radar_valid = g_app_state.radar_valid;
        tmp.radar_updated = g_app_state.radar_updated;
        tmp.music_valid = g_app_state.music_valid;
        tmp.music_rev = g_app_state.music_rev;
        memcpy(tmp.m_state, g_app_state.m_state, sizeof(tmp.m_state));
        memcpy(tmp.m_title, g_app_state.m_title, sizeof(tmp.m_title));
        memcpy(tmp.m_artist, g_app_state.m_artist, sizeof(tmp.m_artist));
        memcpy(tmp.m_album, g_app_state.m_album, sizeof(tmp.m_album));
        memcpy(tmp.m_app, g_app_state.m_app, sizeof(tmp.m_app));
        tmp.m_pos = g_app_state.m_pos;
        tmp.m_dur = g_app_state.m_dur;
        tmp.m_pos_sample_ms = g_app_state.m_pos_sample_ms;
        tmp.m_vol = g_app_state.m_vol;
        memcpy(tmp.m_art_id, g_app_state.m_art_id, sizeof(tmp.m_art_id));
        tmp.m_art_rev = g_app_state.m_art_rev;
        tmp.have_art = g_app_state.have_art;
        tmp.art_seq = g_app_state.art_seq;
        tmp.timer_preset = g_app_state.timer_preset;
        tmp.timer_left = g_app_state.timer_left;
        tmp.timer_running = g_app_state.timer_running;
        tmp.timer_done_alert = g_app_state.timer_done_alert;
        tmp.sel_clip = g_app_state.sel_clip;
        tmp.nclip = g_app_state.nclip;
        memcpy(tmp.clips, g_app_state.clips, sizeof(tmp.clips));
        tmp.have_pin = g_app_state.have_pin;
        tmp.pin_is_img = g_app_state.pin_is_img;
        tmp.pin_rev = g_app_state.pin_rev;
        memcpy(tmp.pin_note, g_app_state.pin_note, sizeof(tmp.pin_note));
        tmp.pin_seq = g_app_state.pin_seq;
        tmp.teams_conn = g_app_state.teams_conn;
        memcpy(tmp.teams_acc, g_app_state.teams_acc, sizeof(tmp.teams_acc));
        memcpy(tmp.teams_err, g_app_state.teams_err, sizeof(tmp.teams_err));
        memcpy(tmp.meets, g_app_state.meets, sizeof(tmp.meets));
        tmp.nmeets = g_app_state.nmeets;
        memcpy(tmp.tasks, g_app_state.tasks, sizeof(tmp.tasks));
        tmp.ntasks = g_app_state.ntasks;
        memcpy(tmp.notifs, g_app_state.notifs, sizeof(tmp.notifs));
        tmp.nnotifs = g_app_state.nnotifs;
        tmp.wifi_up = g_app_state.wifi_up;
        tmp.wifi_rssi = g_app_state.wifi_rssi;
        memcpy(tmp.ip_str, g_app_state.ip_str, sizeof(tmp.ip_str));
        g_app_state = tmp;
        xSemaphoreGive(g_state_mutex);
    }
    s_consec_fails = 0;
    s_hub_backoff_ms = 0;
    s_next_hub_try_ms = 0;
    return true;
}

static bool fetch_pc(void) {
    WiFiClient cli;
    HttpResp r;
    if (!http_open(cli, "GET", "/pc", s_etag_pc, r)) { cli.stop(); return false; }
    if (r.status == 304) { cli.stop(); mark_hub_ok(); return true; }
    if (r.status != 200) { cli.stop(); return false; }

    // Read all TCP lines OUTSIDE g_state_mutex so Core 1 UI is never stalled!
    char lines_buf[32][160];
    int nlines = 0;
    uint32_t dl = millis() + HTTP_TIMEOUT_MS;
    while (nlines < 32 && read_line_cr(cli, lines_buf[nlines], sizeof(lines_buf[0]), dl)) {
        if (lines_buf[nlines][0]) nlines++;
    }
    cli.stop();
    if (nlines == 0) return false;

    if (xSemaphoreTake(g_state_mutex, pdMS_TO_TICKS(80)) != pdTRUE) return false;
    uint8_t p_mic = g_app_state.mic_muted, p_spk = g_app_state.spk_muted;
    int8_t p_bright = g_app_state.pc_bright;
    for (int i = 0; i < nlines; i++) parse_pc_line(g_app_state, lines_buf[i]);
    uint32_t tnow = millis();
    if ((int32_t)(tnow - g_hold_brt_until_ms) < 0) g_app_state.pc_bright = p_bright;
    if ((int32_t)(tnow - g_hold_mic_until_ms) < 0) g_app_state.mic_muted = p_mic;
    if ((int32_t)(tnow - g_hold_spk_until_ms) < 0) g_app_state.spk_muted = p_spk;
    g_app_state.hub_online = true;
    g_app_state.last_hub_ok_ms = tnow;
    g_app_state.state_rev++;
    xSemaphoreGive(g_state_mutex);
    if (r.etag[0]) sanitize_hdr_val(s_etag_pc, sizeof(s_etag_pc), r.etag);
    mark_hub_ok();
    return true;
}

static bool fetch_album_art_rgb96(const char *art_id, int32_t art_rev) {
    if (board_get_free_heap() < HEAP_FLOOR_FREE_BYTES ||
        board_get_largest_free_block() < HEAP_FLOOR_LARGEST_B) {
        return false;
    }
    WiFiClient cli;
    HttpResp r;
    char enc_id[32], path[64];
    url_encode(enc_id, sizeof(enc_id), art_id);
    snprintf(path, sizeof(path), "/art/%s?fmt=rgb565", enc_id);
    if (!http_open(cli, "GET", path, nullptr, r) || r.status != 200 || r.content_len != ART_BYTES) {
        cli.stop();
        return false;
    }
    uint8_t *dst = (uint8_t *)g_album_art;
    size_t got = 0;
    uint32_t dl = millis() + 4000u;
    uint32_t last_rx = millis();
    if (!g_art_mutex || xSemaphoreTake(g_art_mutex, pdMS_TO_TICKS(150)) != pdTRUE) {
        cli.stop();
        return false;
    }
    g_album_art_ready = false; // prevent UI from drawing partial art during overwrite
    while (got < ART_BYTES && (int32_t)(millis() - dl) < 0) {
        int avail = cli.available();
        if (avail > 0) {
            size_t want = ART_BYTES - got;
            if ((size_t)avail < want) want = (size_t)avail;
            int n = cli.read(dst + got, want);
            if (n > 0) { got += (size_t)n; last_rx = millis(); }
        } else if (!cli.connected() || (millis() - last_rx > 1200u)) {
            break;
        } else {
            vTaskDelay(pdMS_TO_TICKS(2));
        }
    }
    xSemaphoreGive(g_art_mutex);
    cli.stop();
    if (got == ART_BYTES) {
        g_album_art_ready = true;
        snprintf(s_last_art_key, sizeof(s_last_art_key), "%s:%ld", art_id, (long)art_rev);
        if (xSemaphoreTake(g_state_mutex, pdMS_TO_TICKS(50)) == pdTRUE) {
            g_app_state.art_seq++;
            g_app_state.state_rev++;
            xSemaphoreGive(g_state_mutex);
        }
        return true;
    }
    return false;
}

static bool fetch_now(void) {
    WiFiClient cli;
    HttpResp r;
    if (!http_open(cli, "GET", "/now", nullptr, r) || r.status != 200) { cli.stop(); return false; }

    // Read all TCP lines OUTSIDE g_state_mutex so Core 1 UI never stalls
    char lines_buf[32][160];
    int nlines = 0;
    uint32_t now_ms = millis();
    uint32_t dl = now_ms + HTTP_TIMEOUT_MS;
    while (nlines < 32 && read_line_cr(cli, lines_buf[nlines], sizeof(lines_buf[0]), dl)) {
        if (lines_buf[nlines][0]) nlines++;
    }
    cli.stop();
    if (nlines == 0) return false;

    char art_id[12] = {0};
    int32_t art_rev = 0;
    bool have_art = false;

    if (xSemaphoreTake(g_state_mutex, pdMS_TO_TICKS(80)) == pdTRUE) {
        uint8_t p_vol = g_app_state.m_vol, p_mic = g_app_state.mic_muted, p_spk = g_app_state.spk_muted;
        char p_state[12]; memcpy(p_state, g_app_state.m_state, sizeof(p_state));
        int32_t p_pos = g_app_state.m_pos; uint32_t p_pos_ms = g_app_state.m_pos_sample_ms;
        for (int i = 0; i < nlines; i++) parse_now_line(g_app_state, lines_buf[i], now_ms);
        uint32_t tnow = millis();
        if ((int32_t)(tnow - g_hold_vol_until_ms) < 0) g_app_state.m_vol = p_vol;
        if ((int32_t)(tnow - g_hold_mic_until_ms) < 0) g_app_state.mic_muted = p_mic;
        if ((int32_t)(tnow - g_hold_spk_until_ms) < 0) g_app_state.spk_muted = p_spk;
        if ((int32_t)(tnow - g_hold_play_until_ms) < 0) memcpy(g_app_state.m_state, p_state, sizeof(p_state));
        if ((int32_t)(tnow - g_hold_seek_until_ms) < 0) { g_app_state.m_pos = p_pos; g_app_state.m_pos_sample_ms = p_pos_ms; }
        strncpy(art_id, g_app_state.m_art_id, sizeof(art_id) - 1);
        art_rev = g_app_state.m_art_rev;
        have_art = g_app_state.have_art;
        g_app_state.state_rev++;
        xSemaphoreGive(g_state_mutex);
    }

    if (have_art && art_id[0]) {
        char key[28];
        snprintf(key, sizeof(key), "%s:%ld", art_id, (long)art_rev);
        if (strcmp(key, s_last_art_key) != 0) fetch_album_art_rgb96(art_id, art_rev);
    } else {
        s_last_art_key[0] = '\0';
        g_album_art_ready = false;
    }
    return true;
}

static bool fetch_radar(void) {
    WiFiClient cli;
    HttpResp r;
    if (!http_open(cli, "GET", "/radar", nullptr, r) || r.status != 200) { cli.stop(); return false; }
    static Aircraft ac_tmp[MAX_AC];
    uint8_t cnt = 0;
    uint32_t upd = 0;
    AppState &dummy = s_scratch;
    dummy.naircraft = 0; dummy.radar_updated = 0;
    char line[256];
    uint32_t dl = millis() + HTTP_TIMEOUT_MS + 500u;
    int lines = 0;
    while (lines++ < 64 && read_line_cr(cli, line, sizeof(line), dl)) {
        if (!line[0]) continue;
        dummy.naircraft = cnt;
        parse_radar_line(dummy, line);
        if (dummy.naircraft > cnt && cnt < MAX_AC) {
            ac_tmp[cnt] = dummy.aircraft[cnt];
            cnt++;
        }
        if (dummy.radar_updated) upd = dummy.radar_updated;
    }
    cli.stop();
    if (xSemaphoreTake(g_state_mutex, pdMS_TO_TICKS(80)) == pdTRUE) {
        memcpy(g_app_state.aircraft, ac_tmp, sizeof(Aircraft) * cnt);
        g_app_state.naircraft = cnt;
        g_app_state.radar_valid = true;
        if (upd) g_app_state.radar_updated = upd;
        g_app_state.state_rev++;
        xSemaphoreGive(g_state_mutex);
    }
    return true;
}

static bool fetch_news(uint8_t cat) {
    if (cat >= 6) cat = 0;
    WiFiClient cli;
    HttpResp r;
    char path[56];
    snprintf(path, sizeof(path), "/news?cat=%s&page=1&size=%d", kNewsCats[cat], MAX_NEWS);
    if (!http_open(cli, "GET", path, nullptr, r) || r.status != 200) {
        cli.stop();
        if (xSemaphoreTake(g_state_mutex, pdMS_TO_TICKS(50)) == pdTRUE) {
            g_app_state.news_loading = false;
            g_app_state.news_failed = true;
            g_app_state.state_rev++;
            xSemaphoreGive(g_state_mutex);
        }
        return false;
    }
    AppState &dummy = s_scratch;
    dummy.nnews = 0;
    char line[420];
    uint32_t dl = millis() + HTTP_TIMEOUT_MS + 1000u;
    int lines = 0;
    while (lines++ < 48 && read_line_cr(cli, line, sizeof(line), dl)) {
        if (line[0]) parse_news_line(dummy, line);
    }
    cli.stop();
    if (xSemaphoreTake(g_state_mutex, pdMS_TO_TICKS(80)) == pdTRUE) {
        memcpy(g_app_state.news, dummy.news, sizeof(dummy.news));
        g_app_state.nnews = dummy.nnews;
        g_app_state.news_cat = cat;
        g_app_state.news_loading = false;
        g_app_state.news_failed = false;
        g_app_state.state_rev++;
        xSemaphoreGive(g_state_mutex);
    }
    return true;
}

static bool fetch_stock_detail(const char *sym, uint8_t range) {
    static const char *const kRanges[4] = {"1d", "1w", "1m", "1y"};
    if (!sym || !sym[0]) return false;
    if (range >= 4) range = 0;
    WiFiClient cli;
    HttpResp r;
    char enc_sym[64], path[112];
    url_encode(enc_sym, sizeof(enc_sym), sym);
    snprintf(path, sizeof(path), "/stock?sym=%s&range=%s", enc_sym, kRanges[range]);
    if (!http_open(cli, "GET", path, nullptr, r) || r.status != 200) {
        cli.stop();
        if (xSemaphoreTake(g_state_mutex, pdMS_TO_TICKS(50)) == pdTRUE) {
            g_app_state.detail.loading = false;
            g_app_state.detail.failed = true;
            g_app_state.state_rev++;
            xSemaphoreGive(g_state_mutex);
        }
        return false;
    }
    AppState &dummy = s_scratch;
    dummy.detail = StockDetail{};
    dummy.detail.range = range;
    char line[320];
    uint32_t dl = millis() + HTTP_TIMEOUT_MS + 500u;
    int lines = 0;
    while (lines++ < 48 && read_line_cr(cli, line, sizeof(line), dl)) {
        if (line[0]) parse_stock_line(dummy, line);
    }
    cli.stop();
    dummy.detail.loading = false;
    dummy.detail.failed = !dummy.detail.valid;
    if (xSemaphoreTake(g_state_mutex, pdMS_TO_TICKS(80)) == pdTRUE) {
        g_app_state.detail = dummy.detail;
        g_app_state.state_rev++;
        xSemaphoreGive(g_state_mutex);
    }
    return true;
}

static bool fetch_comms(void) {
    WiFiClient cli;
    HttpResp r;
    if (!http_open(cli, "GET", "/comms", nullptr, r) || r.status != 200) { cli.stop(); return false; }
    AppState &dummy = s_scratch;
    dummy.teams_conn = false; dummy.teams_acc[0] = '\0'; dummy.teams_err[0] = '\0';
    dummy.nmeets = 0; dummy.ntasks = 0; dummy.nnotifs = 0;
    char line[256];
    uint32_t dl = millis() + HTTP_TIMEOUT_MS;
    int lines = 0;
    while (lines++ < 64 && read_line_cr(cli, line, sizeof(line), dl)) {
        if (line[0]) parse_comms_line(dummy, line);
    }
    cli.stop();
    if (xSemaphoreTake(g_state_mutex, pdMS_TO_TICKS(80)) == pdTRUE) {
        g_app_state.teams_conn = dummy.teams_conn;
        memcpy(g_app_state.teams_acc, dummy.teams_acc, sizeof(dummy.teams_acc));
        memcpy(g_app_state.teams_err, dummy.teams_err, sizeof(dummy.teams_err));
        memcpy(g_app_state.meets, dummy.meets, sizeof(dummy.meets));
        g_app_state.nmeets = dummy.nmeets;
        memcpy(g_app_state.tasks, dummy.tasks, sizeof(dummy.tasks));
        g_app_state.ntasks = dummy.ntasks;
        memcpy(g_app_state.notifs, dummy.notifs, sizeof(dummy.notifs));
        g_app_state.nnotifs = dummy.nnotifs;
        g_app_state.notif_cnt = dummy.nnotifs;
        g_app_state.mic_muted = dummy.mic_muted;
        g_app_state.spk_muted = dummy.spk_muted;
        g_app_state.state_rev++;
        xSemaphoreGive(g_state_mutex);
    }
    return true;
}

static bool fetch_clip(void) {
    WiFiClient cli;
    HttpResp r;
    if (!http_open(cli, "GET", "/clip", nullptr, r) || r.status != 200) { cli.stop(); return false; }
    AppState &dummy = s_scratch;
    dummy.nclip = 0;
    char line[200];
    uint32_t dl = millis() + HTTP_TIMEOUT_MS;
    int lines = 0;
    while (lines++ < 16 && read_line_cr(cli, line, sizeof(line), dl)) {
        if (line[0]) parse_clip_line(dummy, line);
    }
    cli.stop();
    if (xSemaphoreTake(g_state_mutex, pdMS_TO_TICKS(80)) == pdTRUE) {
        g_app_state.nclip = dummy.nclip;
        memcpy(g_app_state.clips, dummy.clips, sizeof(dummy.clips));
        if (g_app_state.sel_clip >= g_app_state.nclip) g_app_state.sel_clip = 0;
        g_app_state.state_rev++;
        xSemaphoreGive(g_state_mutex);
    }
    return true;
}

static bool fetch_pin_thumb(void) {
    if (board_get_free_heap() < HEAP_FLOOR_FREE_BYTES ||
        board_get_largest_free_block() < HEAP_FLOOR_LARGEST_B) {
        return false;
    }
    WiFiClient cli;
    HttpResp r;
    if (!http_open(cli, "GET", "/pin/art", nullptr, r) || r.status != 200 || r.content_len != PIN_SRC_BYTES) {
        cli.stop();
        return false;
    }
    uint8_t rowbuf[60];
    memset(g_pin_thumb, 0, PIN_THUMB_BYTES);
    uint32_t dl = millis() + 4000u;
    uint32_t last_rx = millis();
    for (int y = 0; y < PIN_SRC_H; y++) {
        size_t got = 0;
        while (got < 60 && millis() < dl) {
            int avail = cli.available();
            if (avail > 0) {
                int n = cli.read(rowbuf + got, 60 - got);
                if (n > 0) { got += (size_t)n; last_rx = millis(); }
            } else if (!cli.connected() || (millis() - last_rx > 1200u)) {
                cli.stop();
                return false;
            } else {
                vTaskDelay(pdMS_TO_TICKS(1));
            }
        }
        if (got != 60) { cli.stop(); return false; }
        if ((y & 1) == 0) {
            int dy = y >> 1;
            uint8_t *out_row = g_pin_thumb + dy * (PIN_THUMB_W / 8);
            for (int dx = 0; dx < PIN_THUMB_W; dx++) {
                int sx = dx << 1;
                if ((rowbuf[sx >> 3] >> (7 - (sx & 7))) & 1) {
                    out_row[dx >> 3] |= (uint8_t)(0x80 >> (dx & 7));
                }
            }
        }
    }
    cli.stop();
    g_pin_thumb_ready = true;
    return true;
}

static bool fetch_pin(void) {
    WiFiClient cli;
    HttpResp r;
    if (!http_open(cli, "GET", "/pin", nullptr, r) || r.status != 200) { cli.stop(); return false; }
    AppState &dummy = s_scratch;
    dummy.have_pin = false; dummy.pin_is_img = false; dummy.pin_rev = 0; dummy.pin_note[0] = '\0';
    char line[320];
    uint32_t dl = millis() + HTTP_TIMEOUT_MS;
    int lines = 0;
    while (lines++ < 16 && read_line_cr(cli, line, sizeof(line), dl)) {
        if (line[0]) parse_pin_line(dummy, line);
    }
    cli.stop();
    if (dummy.pin_is_img && dummy.pin_rev != s_last_pin_rev) {
        if (fetch_pin_thumb()) s_last_pin_rev = dummy.pin_rev;
    } else if (!dummy.pin_is_img) {
        g_pin_thumb_ready = false;
    }
    if (xSemaphoreTake(g_state_mutex, pdMS_TO_TICKS(80)) == pdTRUE) {
        g_app_state.have_pin = dummy.have_pin;
        g_app_state.pin_is_img = dummy.pin_is_img;
        g_app_state.pin_rev = dummy.pin_rev;
        memcpy(g_app_state.pin_note, dummy.pin_note, sizeof(dummy.pin_note));
        g_app_state.pin_seq++;
        g_app_state.state_rev++;
        xSemaphoreGive(g_state_mutex);
    }
    return true;
}

static void handle_cmd(const NetCmd &c) {
    char path[112], enc[64];
    switch (c.type) {
        case CMD_REFRESH:
            s_etag_state[0] = '\0';
            s_etag_pc[0] = '\0';
            s_next_hub_try_ms = 0;
            http_post_simple("/refresh");
            fetch_state(g_active_page == PAGE_PC);
            fetch_now();
            break;
        case CMD_OPEN_DETAIL:
            fetch_stock_detail(c.arg, (uint8_t)c.value);
            break;
        case CMD_NEWS_CAT:
            fetch_news((uint8_t)c.value);
            break;
        case CMD_MUSIC_PLAYPAUSE: http_post_simple("/action/playpause"); fetch_now(); break;
        case CMD_MUSIC_NEXT:      http_post_simple("/action/next");      fetch_now(); break;
        case CMD_MUSIC_PREV:      http_post_simple("/action/previous");  fetch_now(); break;
        case CMD_MUSIC_MUTE:      http_post_simple("/action/mute");      fetch_now(); break;
        case CMD_MUSIC_SEEK:
            snprintf(path, sizeof(path), "/action/seek?pos=%ld", (long)c.value);
            http_post_simple(path);
            break;
        case CMD_MUSIC_VOL:
            snprintf(path, sizeof(path), "/action/volume?level=%ld", (long)c.value);
            http_post_simple(path);
            break;
        case CMD_DECK_MIC_MUTE:       http_post_simple("/deck/mic_mute");      fetch_pc(); break;
        case CMD_DECK_SPK_MUTE:       http_post_simple("/deck/spk_mute");      fetch_pc(); break;
        case CMD_DECK_LOCK:           http_post_simple("/deck/lock");          break;
        case CMD_DECK_DISPLAY_SLEEP:  http_post_simple("/deck/sleep_display"); break;
        case CMD_DECK_FOCUS:          http_post_simple("/deck/focus");         fetch_pc(); break;
        case CMD_DECK_POWER:          http_post_simple("/deck/power");         fetch_pc(); break;
        case CMD_DECK_AUDIO:          http_post_simple("/deck/audio");         fetch_pc(); break;
        case CMD_DECK_BRIGHTNESS:
            snprintf(path, sizeof(path), "/deck/brightness?level=%ld", (long)c.value);
            http_post_simple(path);
            break;
        case CMD_DECK_PIN_CLIP:       http_post_simple("/deck/pin_clip");      fetch_pin(); break;
        case CMD_DECK_SHORTCUT:
            url_encode(enc, sizeof(enc), c.arg);
            snprintf(path, sizeof(path), "/deck/shortcut?name=%s", enc);
            http_post_simple(path);
            break;
        case CMD_DECK_LAUNCH:
            url_encode(enc, sizeof(enc), c.arg);
            snprintf(path, sizeof(path), "/deck/launch?app=%s", enc);
            http_post_simple(path);
            break;
        case CMD_DECK_JOB_CLEAR:      http_post_simple("/deck/job_clear");     fetch_pc(); break;
        case CMD_CALL_ACCEPT:
            url_encode(enc, sizeof(enc), c.arg);
            snprintf(path, sizeof(path), "/call/accept?id=%s", enc);
            http_post_simple(path); fetch_now(); break;
        case CMD_CALL_DECLINE:
            url_encode(enc, sizeof(enc), c.arg);
            snprintf(path, sizeof(path), "/call/decline?id=%s", enc);
            http_post_simple(path); fetch_now(); break;
        case CMD_CALL_HANGUP:
            url_encode(enc, sizeof(enc), c.arg);
            snprintf(path, sizeof(path), "/call/hangup?id=%s", enc);
            http_post_simple(path); fetch_now(); break;
        case CMD_CALL_MIC_MUTE:       http_post_simple("/call/mic_mute");      fetch_now(); break;
        case CMD_NOTIF_DISMISS:
            url_encode(enc, sizeof(enc), c.arg);
            snprintf(path, sizeof(path), "/notif/dismiss?id=%s", enc);
            http_post_simple(path); fetch_comms(); break;
        case CMD_NOTIF_CLEAR_ALL:     http_post_simple("/notif/dismiss?id=all"); fetch_comms(); break;
        case CMD_FETCH_COMMS:         fetch_comms(); break;
        case CMD_FETCH_CLIP:          fetch_clip();  break;
        case CMD_FETCH_PIN:           fetch_pin();   break;
        case CMD_FETCH_RADAR:         fetch_radar(); break;
        case CMD_START_PORTAL:        g_portal_requested = true; break;
        default: break;
    }
}

static void handle_cmd_usb(const NetCmd &c) {
    char path[112], enc[64];
    switch (c.type) {
        case CMD_REFRESH:
            usb_post_simple("/refresh");
            usb_fetch_state(s_scratch, g_active_page == PAGE_PC);
            usb_fetch_now();
            break;
        case CMD_OPEN_DETAIL:     usb_fetch_stock_detail(s_scratch, c.arg, (uint8_t)c.value); break;
        case CMD_NEWS_CAT:        usb_fetch_news(s_scratch, (uint8_t)c.value); break;
        case CMD_MUSIC_PLAYPAUSE: usb_post_simple("/action/playpause"); vTaskDelay(pdMS_TO_TICKS(120)); usb_fetch_now(); break;
        case CMD_MUSIC_NEXT:      usb_post_simple("/action/next");      vTaskDelay(pdMS_TO_TICKS(180)); usb_fetch_now(); break;
        case CMD_MUSIC_PREV:      usb_post_simple("/action/previous");  vTaskDelay(pdMS_TO_TICKS(180)); usb_fetch_now(); break;
        case CMD_MUSIC_MUTE:      usb_post_simple("/action/mute");      vTaskDelay(pdMS_TO_TICKS(120)); usb_fetch_now(); break;
        case CMD_MUSIC_SEEK:
            snprintf(path, sizeof(path), "/action/seek?pos=%ld", (long)c.value);
            usb_post_simple(path);
            break;
        case CMD_MUSIC_VOL:
            snprintf(path, sizeof(path), "/action/volume?level=%ld", (long)c.value);
            usb_post_simple(path);
            break;
        case CMD_DECK_MIC_MUTE:      usb_post_simple("/deck/mic_mute");      vTaskDelay(pdMS_TO_TICKS(120)); usb_fetch_pc(); break;
        case CMD_DECK_SPK_MUTE:      usb_post_simple("/deck/spk_mute");      vTaskDelay(pdMS_TO_TICKS(120)); usb_fetch_pc(); break;
        case CMD_DECK_LOCK:          usb_post_simple("/deck/lock");          break;
        case CMD_DECK_DISPLAY_SLEEP: usb_post_simple("/deck/sleep_display"); break;
        case CMD_DECK_FOCUS:         usb_post_simple("/deck/focus");         vTaskDelay(pdMS_TO_TICKS(120)); usb_fetch_pc(); break;
        case CMD_DECK_POWER:         usb_post_simple("/deck/power");         vTaskDelay(pdMS_TO_TICKS(120)); usb_fetch_pc(); break;
        case CMD_DECK_AUDIO:         usb_post_simple("/deck/audio");         vTaskDelay(pdMS_TO_TICKS(150)); usb_fetch_pc(); break;
        case CMD_DECK_BRIGHTNESS:
            snprintf(path, sizeof(path), "/deck/brightness?level=%ld", (long)c.value);
            usb_post_simple(path);
            break;
        case CMD_DECK_PIN_CLIP:      usb_post_simple("/deck/pin_clip");      usb_fetch_pin(s_scratch); break;
        case CMD_DECK_SHORTCUT:
            url_encode(enc, sizeof(enc), c.arg);
            snprintf(path, sizeof(path), "/deck/shortcut?name=%s", enc);
            usb_post_simple(path);
            break;
        case CMD_DECK_LAUNCH:
            url_encode(enc, sizeof(enc), c.arg);
            snprintf(path, sizeof(path), "/deck/launch?app=%s", enc);
            usb_post_simple(path);
            break;
        case CMD_DECK_JOB_CLEAR:     usb_post_simple("/deck/job_clear");     usb_fetch_pc(); break;
        case CMD_CALL_ACCEPT:
            url_encode(enc, sizeof(enc), c.arg);
            snprintf(path, sizeof(path), "/call/accept?id=%s", enc);
            usb_post_simple(path); usb_fetch_now(); break;
        case CMD_CALL_DECLINE:
            url_encode(enc, sizeof(enc), c.arg);
            snprintf(path, sizeof(path), "/call/decline?id=%s", enc);
            usb_post_simple(path); usb_fetch_now(); break;
        case CMD_CALL_HANGUP:
            url_encode(enc, sizeof(enc), c.arg);
            snprintf(path, sizeof(path), "/call/hangup?id=%s", enc);
            usb_post_simple(path); usb_fetch_now(); break;
        case CMD_CALL_MIC_MUTE:      usb_post_simple("/call/mic_mute");      usb_fetch_now(); break;
        case CMD_NOTIF_DISMISS:
            url_encode(enc, sizeof(enc), c.arg);
            snprintf(path, sizeof(path), "/notif/dismiss?id=%s", enc);
            usb_post_simple(path); usb_fetch_comms(s_scratch); break;
        case CMD_NOTIF_CLEAR_ALL:    usb_post_simple("/notif/dismiss?id=all"); usb_fetch_comms(s_scratch); break;
        case CMD_FETCH_COMMS:        usb_fetch_comms(s_scratch); break;
        case CMD_FETCH_CLIP:         usb_fetch_clip(s_scratch);  break;
        case CMD_FETCH_PIN:          usb_fetch_pin(s_scratch);   break;
        case CMD_FETCH_RADAR:        usb_fetch_radar(s_scratch); break;
        case CMD_START_PORTAL:       g_portal_requested = true;  break;
        default: break;
    }
}

static void net_task_fn(void *param) {
    (void)param;
    esp_task_wdt_add(nullptr);
    settings_load(s_cfg);

    usb_link_init();
    usb_link_send_hello();
    bool wifi_started = false;
    bool usb_mode = (USB_USE_DEFAULT != 0);
    uint32_t t_hello = millis();

    // Brief USB handshake probe (zero wait on UI — Core 1 runs independently!)
    uint32_t probe_end = millis() + 2500u;
    while (millis() < probe_end) {
        esp_task_wdt_reset();
        if (usb_link_poll_handshake()) { usb_mode = true; break; }
        vTaskDelay(pdMS_TO_TICKS(50));
    }

    if (usb_mode && usb_link_is_active()) {
        WiFi.mode(WIFI_OFF); // Reclaim ~50 KB RAM & radio power when running over USB
    } else if (s_cfg.wifi_ssid[0]) {
        WiFi.onEvent(on_wifi_event);
        WiFi.mode(WIFI_STA);
        WiFi.setAutoReconnect(true);
        WiFi.setSleep(WIFI_PS_MIN_MODEM);
        WiFi.begin(s_cfg.wifi_ssid, s_cfg.wifi_pass);
        s_last_wifi_try_ms = millis();
        wifi_started = true;
    } else {
        // Stay in quiet USB-wait mode on Home screen (instant connect when usb_bridge.py launches).
        // User can hold BOOT (4s) or tap Settings -> AP Setup for Wi-Fi portal anytime.
        WiFi.mode(WIFI_OFF);
        if (xSemaphoreTake(g_state_mutex, pdMS_TO_TICKS(50)) == pdTRUE) {
            strncpy(g_app_state.ip_str, "USB-COM", sizeof(g_app_state.ip_str) - 1);
            strncpy(g_app_state.hub_err, "Waiting USB", sizeof(g_app_state.hub_err) - 1);
            g_app_state.state_rev++;
            xSemaphoreGive(g_state_mutex);
        }
    }

    uint32_t t_state = 0, t_pc = 0, t_now = 0, t_radar = 0, t_comms = 0, t_news = 0;
    uint8_t last_pg = 0xFF;
    bool first_sync = true;

    while (true) {
        esp_task_wdt_reset();
        g_net_heartbeat_ms = millis();

        if (g_portal_requested) {
            if (!portal_is_active()) portal_start();
            portal_handle();
            vTaskDelay(pdMS_TO_TICKS(15));
            continue;
        }

        uint32_t now = millis();

        // Always allow USB bridge to attach dynamically at any time
        if (!usb_link_is_active() && usb_link_poll_handshake()) {
            if (wifi_started) { WiFi.disconnect(true); WiFi.mode(WIFI_OFF); wifi_started = false; }
            first_sync = true;
            t_state = 0; t_pc = 0; t_now = 0;
        }

        // ---- USB-SERIAL MODE (primary plug-and-play transport) ----
        if (usb_link_is_active() || !wifi_started) {
            if (!usb_link_is_active()) {
                if (now - t_hello >= 1200u) { t_hello = now; usb_link_send_hello(); }
                vTaskDelay(pdMS_TO_TICKS(45));
                continue;
            }
            NetCmd cmd;
            bool has_vol = false, has_brt = false, has_seek = false;
            int32_t latest_vol = 0, latest_brt = 0, latest_seek = 0;
            while (g_cmd_queue && xQueueReceive(g_cmd_queue, &cmd, 0) == pdTRUE) {
                if (cmd.type == CMD_MUSIC_VOL)       { has_vol = true;  latest_vol = cmd.value;  continue; }
                if (cmd.type == CMD_DECK_BRIGHTNESS) { has_brt = true;  latest_brt = cmd.value;  continue; }
                if (cmd.type == CMD_MUSIC_SEEK)      { has_seek = true; latest_seek = cmd.value; continue; }
                handle_cmd_usb(cmd);
                esp_task_wdt_reset();
            }
            if (has_vol)  handle_cmd_usb(NetCmd{CMD_MUSIC_VOL, latest_vol, ""});
            if (has_brt)  handle_cmd_usb(NetCmd{CMD_DECK_BRIGHTNESS, latest_brt, ""});
            if (has_seek) handle_cmd_usb(NetCmd{CMD_MUSIC_SEEK, latest_seek, ""});

            uint8_t pg = g_active_page;
            if (pg != last_pg) {
                last_pg = pg;
                if (pg == PAGE_PC || pg == PAGE_HOME) t_pc = 0;
                if (pg == PAGE_MUSIC || pg == PAGE_HOME) t_now = 0;
                if (pg == PAGE_RADAR) t_radar = 0;
                if (pg == PAGE_COMMS) t_comms = 0;
                if (pg == PAGE_MARKETS) t_news = 0;
            }
            bool on_pc = (pg == PAGE_PC || pg == PAGE_STANDBY);
            if (first_sync || (now - t_state >= POLL_STATE_MS)) {
                t_state = now;
                if (usb_fetch_state(s_scratch, on_pc) && first_sync) {
                    usb_fetch_now();
                    t_now = now;
                    first_sync = false;
                }
                esp_task_wdt_reset(); g_net_heartbeat_ms = millis();
            }
            if (!first_sync && now >= 60000u) board_mark_boot_healthy();
            if (now - t_pc >= (on_pc ? POLL_PC_FAST_MS : POLL_PC_SLOW_MS)) {
                t_pc = now;
                usb_fetch_pc();
                esp_task_wdt_reset(); g_net_heartbeat_ms = millis();
            }
            if (now - t_now >= ((pg == PAGE_MUSIC || pg == PAGE_HOME) ? POLL_NOW_FAST_MS : POLL_NOW_SLOW_MS)) {
                t_now = now;
                usb_fetch_now();
                esp_task_wdt_reset(); g_net_heartbeat_ms = millis();
            }
            if (pg == PAGE_RADAR && (t_radar == 0 || now - t_radar >= POLL_RADAR_MS)) {
                t_radar = now;
                usb_fetch_radar(s_scratch);
                esp_task_wdt_reset(); g_net_heartbeat_ms = millis();
            }
            if (pg == PAGE_COMMS && (t_comms == 0 || now - t_comms >= POLL_COMMS_MS)) {
                t_comms = now;
                usb_fetch_comms(s_scratch);
                esp_task_wdt_reset(); g_net_heartbeat_ms = millis();
            }
            if (pg == PAGE_MARKETS && (t_news == 0 || now - t_news >= POLL_NEWS_MS)) {
                t_news = now;
                uint8_t nc = 0;
                if (xSemaphoreTake(g_state_mutex, pdMS_TO_TICKS(20)) == pdTRUE) { nc = g_app_state.news_cat; xSemaphoreGive(g_state_mutex); }
                usb_fetch_news(s_scratch, nc);
                esp_task_wdt_reset(); g_net_heartbeat_ms = millis();
            }
            vTaskDelay(pdMS_TO_TICKS(35));
            continue;
        }

        // ---- WI-FI MODE (fallback when Wi-Fi configured & USB bridge not attached) ----
        bool wifi_ok = s_wifi_connected && (WiFi.status() == WL_CONNECTED);

        if (!wifi_ok) {
            if (xSemaphoreTake(g_state_mutex, pdMS_TO_TICKS(30)) == pdTRUE) {
                g_app_state.wifi_up = false;
                g_app_state.hub_online = false;
                strncpy(g_app_state.hub_err, "Wi-Fi connecting", sizeof(g_app_state.hub_err) - 1);
                xSemaphoreGive(g_state_mutex);
            }
            if (s_cfg.wifi_ssid[0] && (now - s_last_wifi_try_ms >= s_wifi_backoff_ms)) {
                WiFi.reconnect();
                s_last_wifi_try_ms = now;
                s_wifi_backoff_ms = jitter_ms(s_wifi_backoff_ms < 24000u ? s_wifi_backoff_ms * 2u : 30000u);
            }
            vTaskDelay(pdMS_TO_TICKS(100));
            continue;
        }

        s_wifi_backoff_ms = 2000u;
        if (xSemaphoreTake(g_state_mutex, pdMS_TO_TICKS(30)) == pdTRUE) {
            g_app_state.wifi_up = true;
            g_app_state.wifi_rssi = (int8_t)WiFi.RSSI();
            IPAddress ip = WiFi.localIP();
            snprintf(g_app_state.ip_str, sizeof(g_app_state.ip_str), "%u.%u.%u.%u", ip[0], ip[1], ip[2], ip[3]);
            xSemaphoreGive(g_state_mutex);
        }

        // Drain & coalesce slider commands (brightness/volume/seek) so drags send 1 clean request
        NetCmd cmd;
        bool has_vol = false, has_brt = false, has_seek = false;
        int32_t latest_vol = 0, latest_brt = 0, latest_seek = 0;
        while (g_cmd_queue && xQueueReceive(g_cmd_queue, &cmd, 0) == pdTRUE) {
            if (cmd.type == CMD_MUSIC_VOL)       { has_vol = true;  latest_vol = cmd.value;  continue; }
            if (cmd.type == CMD_DECK_BRIGHTNESS) { has_brt = true;  latest_brt = cmd.value;  continue; }
            if (cmd.type == CMD_MUSIC_SEEK)      { has_seek = true; latest_seek = cmd.value; continue; }
            handle_cmd(cmd);
            esp_task_wdt_reset();
        }
        if (has_vol)  handle_cmd(NetCmd{CMD_MUSIC_VOL, latest_vol, ""});
        if (has_brt)  handle_cmd(NetCmd{CMD_DECK_BRIGHTNESS, latest_brt, ""});
        if (has_seek) handle_cmd(NetCmd{CMD_MUSIC_SEEK, latest_seek, ""});

        // Respect backoff window when hub is down (UI stays instant & responsive)
        if (s_next_hub_try_ms != 0 && (int32_t)(now - s_next_hub_try_ms) < 0) {
            vTaskDelay(pdMS_TO_TICKS(60));
            continue;
        }

        // Periodically try switching back to primary when on fallback
        if (s_using_fallback && (now - s_last_primary_probe_ms >= 60000u)) {
            s_last_primary_probe_ms = now;
            s_using_fallback = false;
            s_etag_state[0] = '\0';
            s_etag_pc[0] = '\0';
        }

        uint8_t pg = g_active_page;
        bool on_pc = (pg == PAGE_PC || pg == PAGE_STANDBY);

        if (first_sync || (now - t_state >= POLL_STATE_MS)) {
            t_state = now;
            if (fetch_state(on_pc) && first_sync) {
                fetch_now();
                t_now = now;
                first_sync = false;
                board_mark_boot_healthy();
            }
        }
        if (now - t_pc >= (on_pc ? POLL_PC_FAST_MS : POLL_PC_SLOW_MS)) {
            t_pc = now;
            fetch_pc();
        }
        if (now - t_now >= ((pg == PAGE_MUSIC || pg == PAGE_HOME) ? POLL_NOW_FAST_MS : POLL_NOW_SLOW_MS)) {
            t_now = now;
            fetch_now();
        }
        if (pg == PAGE_RADAR && (t_radar == 0 || now - t_radar >= POLL_RADAR_MS)) {
            t_radar = now;
            fetch_radar();
        }
        if (pg == PAGE_COMMS && (t_comms == 0 || now - t_comms >= POLL_COMMS_MS)) {
            t_comms = now;
            fetch_comms();
        }
        if (pg == PAGE_MARKETS && (t_news == 0 || now - t_news >= POLL_NEWS_MS)) {
            t_news = now;
            fetch_news(g_app_state.news_cat);
        }
        vTaskDelay(pdMS_TO_TICKS(40));
    }
}

bool net_task_start(void) {
    BaseType_t ok = xTaskCreatePinnedToCore(
        net_task_fn, "cyd_net", NET_TASK_STACK, nullptr,
        NET_TASK_PRIO, nullptr, NET_TASK_CORE);
    return ok == pdPASS;
}

void net_trigger_portal(void) {
    g_portal_requested = true;
}
#else
bool net_task_start(void) { return true; }
void net_trigger_portal(void) {}
#endif
