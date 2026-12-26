// Hardened USB-Serial data transport (ASCII framed @REQ/@RES/@BIN base64 @END).
// Zero Wi-Fi needed: works over the CH340/CP210x USB cable with zero RAM overhead.
#include "usb_link.h"
#include "http_parser.h"
#include "cyd_config.h"
#include "board/board_hal.h"

#if defined(ESP_PLATFORM) || defined(ARDUINO)
#include <Arduino.h>
#include <string.h>
#include <stdio.h>
#include <ctype.h>
#include <math.h>

static uint32_t s_req_id = 1;
static volatile bool s_usb_active = false;
static uint32_t s_last_rx_ok_ms = 0;
static char s_etag_state[24] = {0};
static char s_etag_state_pc[24] = {0};
static char s_etag_pc[24]    = {0};
static char s_last_art_key[28] = {0};
static int32_t s_last_pin_rev = -1;
static char s_usb_lines[32][160]; // Shared off-mutex line buffer (keeps RAM lean & UI stall-free)

static int b64_val(unsigned char c) {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}

static size_t b64_decode_line(const char *in, uint8_t *out, size_t max_out) {
    size_t out_n = 0;
    int buf[4], bi = 0;
    for (const char *p = in; *p; p++) {
        if (*p == '=') break;
        int v = b64_val((unsigned char)*p);
        if (v < 0) return 0; // Reject corrupt base64 line instead of shifting quartet phase!
        buf[bi++] = v;
        if (bi == 4) {
            if (out_n + 1 <= max_out) out[out_n++] = (uint8_t)((buf[0] << 2) | (buf[1] >> 4));
            if (out_n + 1 <= max_out) out[out_n++] = (uint8_t)(((buf[1] & 0x0F) << 4) | (buf[2] >> 2));
            if (out_n + 1 <= max_out) out[out_n++] = (uint8_t)(((buf[2] & 0x03) << 6) | buf[3]);
            bi = 0;
        }
    }
    if (bi >= 2 && out_n + 1 <= max_out) out[out_n++] = (uint8_t)((buf[0] << 2) | (buf[1] >> 4));
    if (bi >= 3 && out_n + 1 <= max_out) out[out_n++] = (uint8_t)(((buf[1] & 0x0F) << 4) | (buf[2] >> 2));
    return out_n;
}

static void url_encode_u(char *dst, size_t n, const char *src) {
    static const char kHex[] = "0123456789ABCDEF";
    size_t i = 0;
    for (size_t s = 0; src && src[s] && i + 1 < n; s++) {
        unsigned char c = (unsigned char)src[s];
        if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') dst[i++] = (char)c;
        else if (i + 3 < n) { dst[i++] = '%'; dst[i++] = kHex[(c >> 4) & 0x0F]; dst[i++] = kHex[c & 0x0F]; }
        else break;
    }
    dst[i] = '\0';
}

static bool serial_read_line(char *buf, size_t maxn, uint32_t timeout_ms) {
    size_t len = 0;
    bool overflow = false;
    uint32_t start = millis();
    while (millis() - start < timeout_ms) {
        while (Serial.available() > 0) {
            int c = Serial.read();
            if (c < 0) continue;
            if (c == '\n') {
                if (len > 0 && buf[len - 1] == '\r') len--;
                buf[len] = '\0';
                // On oversized line, discard corrupted payload instead of splitting into bogus TSV
                if (overflow) { buf[0] = '\0'; return true; }
                return true;
            }
            if (len + 1 < maxn) buf[len++] = (char)c;
            else overflow = true;
        }
        vTaskDelay(pdMS_TO_TICKS(1));
    }
    buf[overflow ? 0 : len] = '\0';
    return false;
}

void usb_link_init(void) {
    // Drain boot chatter; caller already ran Serial.setRxBufferSize & Serial.begin
    while (Serial.available() > 0) Serial.read();
    s_usb_active = false;
    s_last_rx_ok_ms = 0;
}

void usb_link_send_hello(void) {
    Serial.printf("@HELLO CYD-Desk %s\n", CYD_FW_VERSION);
    Serial.flush();
}

bool usb_link_is_active(void) {
    if (s_usb_active && (millis() - s_last_rx_ok_ms > 10000u)) {
        s_usb_active = false;
    }
    return s_usb_active;
}

bool usb_link_poll_handshake(void) {
    char line[128];
    while (Serial.available() > 0) {
        if (!serial_read_line(line, sizeof(line), 80)) break;
        if (strncmp(line, "@PONG", 5) == 0 || strncmp(line, "@HELLO_ACK", 10) == 0) {
            s_usb_active = true;
            s_last_rx_ok_ms = millis();
            return true;
        }
    }
    return s_usb_active;
}

static bool send_req_wait_hdr(uint32_t id, const char *method, const char *path,
                              const char *inm, int &status_out, char *etag_out,
                              size_t etag_n, bool &is_bin, int32_t &bin_len) {
    status_out = 0;
    is_bin = false;
    bin_len = 0;
    if (etag_out && etag_n) etag_out[0] = '\0';

    // Clear stale unsolicited lines before sending request
    char line[256];
    while (Serial.available() > 0) {
        if (!serial_read_line(line, sizeof(line), 10)) break;
    }

    Serial.printf("@REQ %lu %s %s %s\n", (unsigned long)id, method, path, (inm && inm[0]) ? inm : "-");
    Serial.flush();

    uint32_t dl = millis() + 2600u;
    while (millis() < dl) {
        if (!serial_read_line(line, sizeof(line), 350)) continue;
        if (strncmp(line, "@PONG", 5) == 0) { s_usb_active = true; s_last_rx_ok_ms = millis(); continue; }
        if (strncmp(line, "@RES ", 5) == 0) {
            unsigned long rid = 0;
            int st = 0;
            long cl = 0;
            char et[24] = {0};
            if (sscanf(line + 5, "%lu %d %ld %23s", &rid, &st, &cl, et) >= 2 && rid == id) {
                status_out = st;
                if (etag_out && etag_n && et[0] && strcmp(et, "-") != 0) {
                    strncpy(etag_out, et, etag_n - 1);
                    etag_out[etag_n - 1] = '\0';
                }
                s_usb_active = true;
                s_last_rx_ok_ms = millis();
                return true;
            }
        } else if (strncmp(line, "@BIN ", 5) == 0) {
            unsigned long rid = 0;
            int st = 0;
            long cl = 0;
            if (sscanf(line + 5, "%lu %d %ld", &rid, &st, &cl) == 3 && rid == id) {
                status_out = st;
                is_bin = true;
                bin_len = (int32_t)cl;
                s_usb_active = true;
                s_last_rx_ok_ms = millis();
                return true;
            }
        }
    }
    return false;
}

static bool is_end_line(const char *line, uint32_t id) {
    if (strncmp(line, "@END ", 5) != 0) return false;
    return (uint32_t)strtoul(line + 5, nullptr, 10) == id;
}

static void mark_usb_state(bool ok, const char *err) {
    if (xSemaphoreTake(g_state_mutex, pdMS_TO_TICKS(50)) == pdTRUE) {
        g_app_state.wifi_up = ok;
        g_app_state.hub_online = ok;
        g_app_state.wifi_rssi = 0;
        strncpy(g_app_state.ip_str, "USB-COM", sizeof(g_app_state.ip_str) - 1);
        if (ok) {
            g_app_state.last_hub_ok_ms = millis();
            g_app_state.hub_err[0] = '\0';
        } else if (err) {
            strncpy(g_app_state.hub_err, err, sizeof(g_app_state.hub_err) - 1);
        }
        g_app_state.state_rev++;
        xSemaphoreGive(g_state_mutex);
    }
}

bool usb_post_simple(const char *path) {
    uint32_t id = s_req_id++;
    int st = 0; bool is_bin = false; int32_t bl = 0;
    if (!send_req_wait_hdr(id, "POST", path, nullptr, st, nullptr, 0, is_bin, bl)) return false;
    char line[128];
    uint32_t dl = millis() + 1200u;
    while (millis() < dl && serial_read_line(line, sizeof(line), 250)) {
        if (is_end_line(line, id)) break;
    }
    return st == 200;
}

bool usb_fetch_state(AppState &tmp, bool pc_view) {
    uint32_t id = s_req_id++;
    int st = 0; bool is_bin = false; int32_t bl = 0;
    char new_etag[24] = {0};
    const char *path = pc_view ? "/state?view=pc" : "/state";
    char *etag_slot = pc_view ? s_etag_state_pc : s_etag_state;
    if (!send_req_wait_hdr(id, "GET", path, etag_slot, st, new_etag, sizeof(new_etag), is_bin, bl)) {
        mark_usb_state(false, "USB wait");
        return false;
    }
    char line[512];
    if (st == 304) {
        uint32_t dl = millis() + 500u;
        while ((int32_t)(millis() - dl) < 0 && serial_read_line(line, sizeof(line), 100)) { if (is_end_line(line, id)) break; }
        mark_usb_state(true, nullptr);
        return true;
    }
    if (st != 200) {
        uint32_t dl = millis() + 600u;
        while ((int32_t)(millis() - dl) < 0 && serial_read_line(line, sizeof(line), 120)) { if (is_end_line(line, id)) break; }
        mark_usb_state(false, st == 403 ? "Auth 403" : "Hub HTTP err");
        return false;
    }

    if (xSemaphoreTake(g_state_mutex, pdMS_TO_TICKS(100)) != pdTRUE) return false;
    tmp = g_app_state;
    xSemaphoreGive(g_state_mutex);

    tmp.ndays = 0; tmp.nidx = 0; tmp.nstk = 0; tmp.nwin = 0; tmp.nlose = 0; tmp.ncal = 0;
    uint32_t dl = millis() + 3000u;
    int got_lines = 0;
    bool saw_end = false;
    while ((int32_t)(millis() - dl) < 0) {
        if (!serial_read_line(line, sizeof(line), 400)) break;
        if (is_end_line(line, id)) { saw_end = true; break; }
        if (line[0] && line[0] != '@') { parse_state_line(tmp, line); got_lines++; }
    }
    // Commit ETag ONLY after complete @END frame so partial reads never poison future polls to 304!
    if (!saw_end || got_lines == 0) { mark_usb_state(false, "USB sync retry"); return false; }
    if (new_etag[0]) { strncpy(etag_slot, new_etag, 23); etag_slot[23] = '\0'; }

    tmp.wifi_up = true;
    tmp.hub_online = true;
    tmp.use_fallback = false;
    tmp.wifi_rssi = 0;
    strncpy(tmp.ip_str, "USB-COM", sizeof(tmp.ip_str) - 1);
    tmp.last_hub_ok_ms = millis();
    tmp.hub_err[0] = '\0';
    tmp.state_rev++;

    if (xSemaphoreTake(g_state_mutex, pdMS_TO_TICKS(100)) == pdTRUE) {
        uint32_t tnow = millis();
        // Honor active optimistic unison holds on /state too (not only /pc and /now)
        if ((int32_t)(tnow - g_hold_brt_until_ms) < 0) tmp.pc_bright = g_app_state.pc_bright;
        if ((int32_t)(tnow - g_hold_mic_until_ms) < 0) tmp.mic_muted = g_app_state.mic_muted;
        if ((int32_t)(tnow - g_hold_spk_until_ms) < 0) tmp.spk_muted = g_app_state.spk_muted;

        bool changed = (!g_app_state.hub_online ||
                        g_app_state.has_pc != tmp.has_pc ||
                        g_app_state.has_weather != tmp.has_weather ||
                        strcmp(g_app_state.clock_s, tmp.clock_s) != 0 ||
                        strcmp(g_app_state.date_s, tmp.date_s) != 0 ||
                        strcmp(g_app_state.place, tmp.place) != 0 ||
                        strcmp(g_app_state.cond, tmp.cond) != 0 ||
                        strcmp(g_app_state.mkt_state, tmp.mkt_state) != 0 ||
                        g_app_state.temp != tmp.temp ||
                        g_app_state.feels != tmp.feels ||
                        g_app_state.hum != tmp.hum ||
                        g_app_state.wind != tmp.wind ||
                        g_app_state.pm25 != tmp.pm25 ||
                        g_app_state.nidx != tmp.nidx ||
                        g_app_state.nstk != tmp.nstk ||
                        g_app_state.ncal != tmp.ncal ||
                        g_app_state.nwin != tmp.nwin ||
                        g_app_state.nlose != tmp.nlose ||
                        (tmp.nidx > 0 && fabsf(g_app_state.idx[0].value - tmp.idx[0].value) > 0.01f) ||
                        (tmp.nidx > 1 && fabsf(g_app_state.idx[1].value - tmp.idx[1].value) > 0.01f) ||
                        (tmp.nwin > 0 && (fabsf(g_app_state.win[0].value - tmp.win[0].value) > 0.01f ||
                                          strcmp(g_app_state.win[0].sym, tmp.win[0].sym) != 0)) ||
                        (tmp.nlose > 0 && (fabsf(g_app_state.lose[0].value - tmp.lose[0].value) > 0.01f ||
                                           strcmp(g_app_state.lose[0].sym, tmp.lose[0].sym) != 0)) ||
                        g_app_state.gpu_temp != tmp.gpu_temp ||
                        g_app_state.gpu_load != tmp.gpu_load ||
                        g_app_state.cpu_load != tmp.cpu_load ||
                        g_app_state.cpu_temp != tmp.cpu_temp ||
                        g_app_state.ram_pct != tmp.ram_pct ||
                        g_app_state.pc_locked != tmp.pc_locked ||
                        g_app_state.call_active != tmp.call_active ||
                        strcmp(g_app_state.job_banner, tmp.job_banner) != 0 ||
                        g_app_state.notif_cnt != tmp.notif_cnt);
        if (!changed) tmp.state_rev = g_app_state.state_rev;
        tmp.detail = g_app_state.detail;
        memcpy(tmp.news, g_app_state.news, sizeof(tmp.news));
        tmp.nnews = g_app_state.nnews; tmp.news_cat = g_app_state.news_cat;
        tmp.news_loading = g_app_state.news_loading; tmp.news_failed = g_app_state.news_failed;
        memcpy(tmp.aircraft, g_app_state.aircraft, sizeof(tmp.aircraft));
        tmp.naircraft = g_app_state.naircraft; tmp.radar_valid = g_app_state.radar_valid;
        tmp.radar_updated = g_app_state.radar_updated;
        tmp.music_valid = g_app_state.music_valid; tmp.music_rev = g_app_state.music_rev;
        memcpy(tmp.m_state, g_app_state.m_state, sizeof(tmp.m_state));
        memcpy(tmp.m_title, g_app_state.m_title, sizeof(tmp.m_title));
        memcpy(tmp.m_artist, g_app_state.m_artist, sizeof(tmp.m_artist));
        memcpy(tmp.m_album, g_app_state.m_album, sizeof(tmp.m_album));
        memcpy(tmp.m_app, g_app_state.m_app, sizeof(tmp.m_app));
        tmp.m_pos = g_app_state.m_pos; tmp.m_dur = g_app_state.m_dur;
        tmp.m_pos_sample_ms = g_app_state.m_pos_sample_ms; tmp.m_vol = g_app_state.m_vol;
        memcpy(tmp.m_art_id, g_app_state.m_art_id, sizeof(tmp.m_art_id));
        tmp.m_art_rev = g_app_state.m_art_rev; tmp.have_art = g_app_state.have_art;
        tmp.art_seq = g_app_state.art_seq;
        tmp.timer_preset = g_app_state.timer_preset; tmp.timer_left = g_app_state.timer_left;
        tmp.timer_running = g_app_state.timer_running; tmp.timer_done_alert = g_app_state.timer_done_alert;
        tmp.sel_clip = g_app_state.sel_clip; tmp.nclip = g_app_state.nclip;
        memcpy(tmp.clips, g_app_state.clips, sizeof(tmp.clips));
        tmp.have_pin = g_app_state.have_pin; tmp.pin_is_img = g_app_state.pin_is_img;
        tmp.pin_rev = g_app_state.pin_rev;
        memcpy(tmp.pin_note, g_app_state.pin_note, sizeof(tmp.pin_note));
        tmp.pin_seq = g_app_state.pin_seq;
        tmp.teams_conn = g_app_state.teams_conn;
        memcpy(tmp.teams_acc, g_app_state.teams_acc, sizeof(tmp.teams_acc));
        memcpy(tmp.teams_err, g_app_state.teams_err, sizeof(tmp.teams_err));
        memcpy(tmp.meets, g_app_state.meets, sizeof(tmp.meets)); tmp.nmeets = g_app_state.nmeets;
        memcpy(tmp.tasks, g_app_state.tasks, sizeof(tmp.tasks)); tmp.ntasks = g_app_state.ntasks;
        memcpy(tmp.notifs, g_app_state.notifs, sizeof(tmp.notifs)); tmp.nnotifs = g_app_state.nnotifs;
        g_app_state = tmp;
        xSemaphoreGive(g_state_mutex);
    }
    return true;
}

bool usb_fetch_pc(void) {
    uint32_t id = s_req_id++;
    int st = 0; bool is_bin = false; int32_t bl = 0;
    char new_etag[24] = {0};
    if (!send_req_wait_hdr(id, "GET", "/pc", s_etag_pc, st, new_etag, sizeof(new_etag), is_bin, bl)) return false;
    char (*lines)[160] = s_usb_lines;
    int nlines = 0;
    if (st == 304) {
        char line[160];
        uint32_t dl = millis() + 400u;
        while (millis() < dl && serial_read_line(line, sizeof(line), 80)) { if (is_end_line(line, id)) break; }
        return true;
    }
    if (st != 200) {
        char line[160];
        uint32_t dl = millis() + 400u;
        while (millis() < dl && serial_read_line(line, sizeof(line), 80)) { if (is_end_line(line, id)) break; }
        return false;
    }
    // Read all serial lines OUTSIDE g_state_mutex so UI never stalls or drops snapshots!
    uint32_t dl = millis() + 1800u;
    bool saw_end = false;
    while ((int32_t)(millis() - dl) < 0 && serial_read_line(lines[nlines], sizeof(lines[0]), 250)) {
        if (is_end_line(lines[nlines], id)) { saw_end = true; break; }
        if (lines[nlines][0] && lines[nlines][0] != '@' && nlines < 31) nlines++;
    }
    if (!saw_end || nlines == 0) return false;
    if (new_etag[0]) { strncpy(s_etag_pc, new_etag, sizeof(s_etag_pc) - 1); s_etag_pc[sizeof(s_etag_pc) - 1] = '\0'; }

    if (xSemaphoreTake(g_state_mutex, pdMS_TO_TICKS(100)) == pdTRUE) {
        bool p_has_pc = g_app_state.has_pc;
        int16_t p_gpu_temp = g_app_state.gpu_temp;
        uint8_t p_gpu_load = g_app_state.gpu_load;
        uint8_t p_cpu_load = g_app_state.cpu_load;
        int16_t p_cpu_temp = g_app_state.cpu_temp;
        uint8_t p_ram_pct = g_app_state.ram_pct;
        uint8_t p_disk_pct = g_app_state.disk_pct;
        uint8_t p_bat = g_app_state.battery;
        uint8_t p_ac = g_app_state.ac;
        int16_t p_fps = g_app_state.fps;
        int8_t p_bright = g_app_state.pc_bright;
        uint8_t p_locked = g_app_state.pc_locked;
        uint8_t p_mic = g_app_state.mic_muted;
        uint8_t p_spk = g_app_state.spk_muted;
        bool p_call = g_app_state.call_active;
        bool was_offline = !g_app_state.hub_online;
        int16_t p_gpu_power = g_app_state.gpu_power;
        int16_t p_gpu_clock = g_app_state.gpu_clock;
        float p_gpu_mem = g_app_state.gpu_mem_used;
        float p_ram_used = g_app_state.ram_used;
        float p_rx = g_app_state.net_rx_mbps;
        float p_tx = g_app_state.net_tx_mbps;
        int16_t p_fps_low = g_app_state.fps_low;
        float p_lat = g_app_state.latency;
        char p_clk[12], p_job[48], p_plan[16], p_aud[24], p_proc[22], p_up[14];
        memcpy(p_clk, g_app_state.clock_s, sizeof(p_clk));
        memcpy(p_job, g_app_state.job_banner, sizeof(p_job));
        memcpy(p_plan, g_app_state.pc_power_plan, sizeof(p_plan));
        memcpy(p_aud, g_app_state.pc_audio_dev, sizeof(p_aud));
        memcpy(p_proc, g_app_state.top_proc, sizeof(p_proc));
        memcpy(p_up, g_app_state.uptime, sizeof(p_up));

        for (int i = 0; i < nlines; i++) parse_pc_line(g_app_state, lines[i]);

        // Keep optimistic local values steady briefly so stale polls never bounce back
        uint32_t tnow = millis();
        if ((int32_t)(tnow - g_hold_brt_until_ms) < 0) g_app_state.pc_bright = p_bright;
        if ((int32_t)(tnow - g_hold_mic_until_ms) < 0) g_app_state.mic_muted = p_mic;
        if ((int32_t)(tnow - g_hold_spk_until_ms) < 0) g_app_state.spk_muted = p_spk;

        bool changed = (p_has_pc != g_app_state.has_pc ||
                        p_gpu_temp != g_app_state.gpu_temp ||
                        p_gpu_load != g_app_state.gpu_load ||
                        p_gpu_power != g_app_state.gpu_power ||
                        p_gpu_clock != g_app_state.gpu_clock ||
                        fabsf(p_gpu_mem - g_app_state.gpu_mem_used) > 0.05f ||
                        p_cpu_load != g_app_state.cpu_load ||
                        p_cpu_temp != g_app_state.cpu_temp ||
                        p_ram_pct != g_app_state.ram_pct ||
                        fabsf(p_ram_used - g_app_state.ram_used) > 0.05f ||
                        p_disk_pct != g_app_state.disk_pct ||
                        p_bat != g_app_state.battery ||
                        p_ac != g_app_state.ac ||
                        p_fps != g_app_state.fps ||
                        p_fps_low != g_app_state.fps_low ||
                        fabsf(p_lat - g_app_state.latency) > 0.5f ||
                        fabsf(p_rx - g_app_state.net_rx_mbps) > 0.1f ||
                        fabsf(p_tx - g_app_state.net_tx_mbps) > 0.1f ||
                        p_bright != g_app_state.pc_bright ||
                        p_locked != g_app_state.pc_locked ||
                        p_mic != g_app_state.mic_muted ||
                        p_spk != g_app_state.spk_muted ||
                        p_call != g_app_state.call_active ||
                        strcmp(p_clk, g_app_state.clock_s) != 0 ||
                        strcmp(p_job, g_app_state.job_banner) != 0 ||
                        strcmp(p_plan, g_app_state.pc_power_plan) != 0 ||
                        strcmp(p_aud, g_app_state.pc_audio_dev) != 0 ||
                        strcmp(p_proc, g_app_state.top_proc) != 0 ||
                        strcmp(p_up, g_app_state.uptime) != 0);
        g_app_state.hub_online = true;
        g_app_state.wifi_up = true;
        g_app_state.last_hub_ok_ms = millis();
        if (changed || was_offline) g_app_state.state_rev++;
        xSemaphoreGive(g_state_mutex);
    }
    return true;
}

static bool usb_fetch_art_rgb96(const char *art_id, int32_t art_rev) {
    uint32_t id = s_req_id++;
    int st = 0; bool is_bin = false; int32_t bl = 0;
    char enc[24], path[56];
    url_encode_u(enc, sizeof(enc), art_id);
    snprintf(path, sizeof(path), "/art/%s?fmt=rgb565", enc);
    if (!send_req_wait_hdr(id, "GET", path, nullptr, st, nullptr, 0, is_bin, bl)) return false;
    char line[320];
    if (st != 200 || !is_bin || bl != ART_BYTES) {
        uint32_t dl = millis() + 1000u;
        while (millis() < dl && serial_read_line(line, sizeof(line), 150)) { if (is_end_line(line, id)) break; }
        return false;
    }
    if (!g_art_mutex || xSemaphoreTake(g_art_mutex, pdMS_TO_TICKS(200)) != pdTRUE) return false;
    uint8_t *dst = (uint8_t *)g_album_art;
    size_t got = 0;
    uint32_t dl = millis() + 5000u;
    while (millis() < dl && serial_read_line(line, sizeof(line), 500)) {
        if (is_end_line(line, id)) break;
        if (strncmp(line, "@B ", 3) == 0 && got < ART_BYTES) {
            got += b64_decode_line(line + 3, dst + got, ART_BYTES - got);
        }
    }
    xSemaphoreGive(g_art_mutex);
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

bool usb_fetch_now(void) {
    uint32_t id = s_req_id++;
    int st = 0; bool is_bin = false; int32_t bl = 0;
    if (!send_req_wait_hdr(id, "GET", "/now", nullptr, st, nullptr, 0, is_bin, bl) || st != 200) return false;
    char (*lines)[160] = s_usb_lines;
    int nlines = 0;
    uint32_t now_ms = millis(), dl = now_ms + 1800u;
    // Read all serial lines OUTSIDE g_state_mutex so UI never misses music updates!
    bool saw_end = false;
    while ((int32_t)(millis() - dl) < 0 && serial_read_line(lines[nlines], sizeof(lines[0]), 250)) {
        if (is_end_line(lines[nlines], id)) { saw_end = true; break; }
        if (lines[nlines][0] && lines[nlines][0] != '@' && nlines < 31) nlines++;
    }
    if (!saw_end || nlines == 0) return false;

    char art_id[12] = {0};
    int32_t art_rev = 0;
    bool have_art = false;
    if (xSemaphoreTake(g_state_mutex, pdMS_TO_TICKS(100)) == pdTRUE) {
        char p_state[12], p_title[56], p_artist[48], p_album[40], p_app[20], p_aid[12];
        uint8_t p_vol = g_app_state.m_vol, p_mic = g_app_state.mic_muted, p_spk = g_app_state.spk_muted;
        bool p_call = g_app_state.call_active, p_hart = g_app_state.have_art;
        int32_t p_rev = g_app_state.music_rev, p_dur = g_app_state.m_dur, p_arev = g_app_state.m_art_rev;
        memcpy(p_state, g_app_state.m_state, sizeof(p_state));
        memcpy(p_title, g_app_state.m_title, sizeof(p_title));
        memcpy(p_artist, g_app_state.m_artist, sizeof(p_artist));
        memcpy(p_album, g_app_state.m_album, sizeof(p_album));
        memcpy(p_app, g_app_state.m_app, sizeof(p_app));
        memcpy(p_aid, g_app_state.m_art_id, sizeof(p_aid));

        int32_t p_pos = g_app_state.m_pos;
        uint32_t p_pos_ms = g_app_state.m_pos_sample_ms;
        for (int i = 0; i < nlines; i++) parse_now_line(g_app_state, lines[i], now_ms);

        // Preserve fresh local control changes for 1.8s so PC & CYD stay in unison
        uint32_t tnow = millis();
        if ((int32_t)(tnow - g_hold_vol_until_ms) < 0) g_app_state.m_vol = p_vol;
        if ((int32_t)(tnow - g_hold_mic_until_ms) < 0) g_app_state.mic_muted = p_mic;
        if ((int32_t)(tnow - g_hold_spk_until_ms) < 0) g_app_state.spk_muted = p_spk;
        if ((int32_t)(tnow - g_hold_play_until_ms) < 0) memcpy(g_app_state.m_state, p_state, sizeof(p_state));
        if ((int32_t)(tnow - g_hold_seek_until_ms) < 0) {
            g_app_state.m_pos = p_pos;
            g_app_state.m_pos_sample_ms = p_pos_ms;
        }
        g_app_state.hub_online = true;
        g_app_state.wifi_up = true;
        g_app_state.last_hub_ok_ms = tnow;

        strncpy(art_id, g_app_state.m_art_id, sizeof(art_id) - 1);
        art_rev = g_app_state.m_art_rev;
        have_art = g_app_state.have_art;
        bool meta_changed = (p_rev != g_app_state.music_rev ||
                             strcmp(p_state, g_app_state.m_state) != 0 ||
                             strcmp(p_title, g_app_state.m_title) != 0 ||
                             strcmp(p_artist, g_app_state.m_artist) != 0 ||
                             strcmp(p_album, g_app_state.m_album) != 0 ||
                             strcmp(p_app, g_app_state.m_app) != 0 ||
                             strcmp(p_aid, g_app_state.m_art_id) != 0 ||
                             p_arev != g_app_state.m_art_rev ||
                             p_hart != g_app_state.have_art ||
                             p_dur != g_app_state.m_dur ||
                             p_vol != g_app_state.m_vol ||
                             abs(p_pos - g_app_state.m_pos) >= 3 ||
                             p_mic != g_app_state.mic_muted ||
                             p_spk != g_app_state.spk_muted ||
                             p_call != g_app_state.call_active);
        if (meta_changed) g_app_state.state_rev++;
        xSemaphoreGive(g_state_mutex);
    }
    if (have_art && art_id[0]) {
        char key[28];
        snprintf(key, sizeof(key), "%s:%ld", art_id, (long)art_rev);
        if (strcmp(key, s_last_art_key) != 0) {
            g_album_art_ready = false; // clear previous song's cover art while loading new one
            usb_fetch_art_rgb96(art_id, art_rev);
        }
    } else {
        if (s_last_art_key[0] != '\0' || g_album_art_ready) {
            s_last_art_key[0] = '\0';
            g_album_art_ready = false;
            if (xSemaphoreTake(g_state_mutex, pdMS_TO_TICKS(50)) == pdTRUE) {
                g_app_state.art_seq++;
                g_app_state.state_rev++;
                xSemaphoreGive(g_state_mutex);
            }
        }
    }
    return true;
}

bool usb_fetch_radar(AppState &dummy) {
    uint32_t id = s_req_id++;
    int st = 0; bool is_bin = false; int32_t bl = 0;
    if (!send_req_wait_hdr(id, "GET", "/radar", nullptr, st, nullptr, 0, is_bin, bl) || st != 200) return false;
    dummy.naircraft = 0; dummy.radar_updated = 0;
    char line[280];
    uint32_t dl = millis() + 2600u;
    bool saw_end = false;
    while ((int32_t)(millis() - dl) < 0 && serial_read_line(line, sizeof(line), 350)) {
        if (is_end_line(line, id)) { saw_end = true; break; }
        if (line[0] && line[0] != '@') parse_radar_line(dummy, line);
    }
    if (!saw_end) return false;
    if (xSemaphoreTake(g_state_mutex, pdMS_TO_TICKS(80)) == pdTRUE) {
        memcpy(g_app_state.aircraft, dummy.aircraft, sizeof(Aircraft) * dummy.naircraft);
        g_app_state.naircraft = dummy.naircraft;
        g_app_state.radar_valid = true;
        if (dummy.radar_updated) g_app_state.radar_updated = dummy.radar_updated;
        g_app_state.state_rev++;
        xSemaphoreGive(g_state_mutex);
    }
    return true;
}

bool usb_fetch_news(AppState &dummy, uint8_t cat) {
    if (cat >= 6) cat = 0;
    uint32_t id = s_req_id++;
    int st = 0; bool is_bin = false; int32_t bl = 0;
    char path[56];
    snprintf(path, sizeof(path), "/news?cat=%s&page=1&size=%d", kNewsCats[cat], MAX_NEWS);
    if (!send_req_wait_hdr(id, "GET", path, nullptr, st, nullptr, 0, is_bin, bl) || st != 200) {
        if (xSemaphoreTake(g_state_mutex, pdMS_TO_TICKS(50)) == pdTRUE) {
            g_app_state.news_loading = false; g_app_state.news_failed = true; g_app_state.state_rev++;
            xSemaphoreGive(g_state_mutex);
        }
        return false;
    }
    dummy.nnews = 0;
    static char news_line[768];
    uint32_t dl = millis() + 3000u;
    bool saw_end = false;
    while ((int32_t)(millis() - dl) < 0 && serial_read_line(news_line, sizeof(news_line), 400)) {
        if (is_end_line(news_line, id)) { saw_end = true; break; }
        if (news_line[0] && news_line[0] != '@') parse_news_line(dummy, news_line);
    }
    if (!saw_end) {
        if (xSemaphoreTake(g_state_mutex, pdMS_TO_TICKS(50)) == pdTRUE) {
            g_app_state.news_loading = false; g_app_state.news_failed = true; g_app_state.state_rev++;
            xSemaphoreGive(g_state_mutex);
        }
        return false;
    }
    if (xSemaphoreTake(g_state_mutex, pdMS_TO_TICKS(80)) == pdTRUE) {
        memcpy(g_app_state.news, dummy.news, sizeof(dummy.news));
        g_app_state.nnews = dummy.nnews; g_app_state.news_cat = cat;
        g_app_state.news_loading = false;
        g_app_state.news_failed = (dummy.nnews == 0);
        g_app_state.state_rev++;
        xSemaphoreGive(g_state_mutex);
    }
    return true;
}

bool usb_fetch_stock_detail(AppState &dummy, const char *sym, uint8_t range) {
    static const char *const kRanges[4] = {"1d", "1w", "1m", "1y"};
    if (!sym || !sym[0]) return false;
    if (range >= 4) range = 0;
    uint32_t id = s_req_id++;
    int st = 0; bool is_bin = false; int32_t bl = 0;
    char enc[64], path[112];
    url_encode_u(enc, sizeof(enc), sym);
    snprintf(path, sizeof(path), "/stock?sym=%s&range=%s", enc, kRanges[range]);
    if (!send_req_wait_hdr(id, "GET", path, nullptr, st, nullptr, 0, is_bin, bl) || st != 200) {
        if (xSemaphoreTake(g_state_mutex, pdMS_TO_TICKS(50)) == pdTRUE) {
            g_app_state.detail.loading = false; g_app_state.detail.failed = true; g_app_state.state_rev++;
            xSemaphoreGive(g_state_mutex);
        }
        return false;
    }
    dummy.detail = StockDetail{};
    dummy.detail.range = range;
    static char stk_line[512];
    uint32_t dl = millis() + 2600u;
    bool saw_end = false;
    while ((int32_t)(millis() - dl) < 0 && serial_read_line(stk_line, sizeof(stk_line), 350)) {
        if (is_end_line(stk_line, id)) { saw_end = true; break; }
        if (stk_line[0] && stk_line[0] != '@') parse_stock_line(dummy, stk_line);
    }
    if (!saw_end) {
        if (xSemaphoreTake(g_state_mutex, pdMS_TO_TICKS(50)) == pdTRUE) {
            g_app_state.detail.loading = false; g_app_state.detail.failed = true; g_app_state.state_rev++;
            xSemaphoreGive(g_state_mutex);
        }
        return false;
    }
    dummy.detail.loading = false;
    dummy.detail.failed = !dummy.detail.valid;
    if (xSemaphoreTake(g_state_mutex, pdMS_TO_TICKS(80)) == pdTRUE) {
        g_app_state.detail = dummy.detail;
        g_app_state.state_rev++;
        xSemaphoreGive(g_state_mutex);
    }
    return true;
}

bool usb_fetch_comms(AppState &dummy) {
    uint32_t id = s_req_id++;
    int st = 0; bool is_bin = false; int32_t bl = 0;
    if (!send_req_wait_hdr(id, "GET", "/comms", nullptr, st, nullptr, 0, is_bin, bl) || st != 200) return false;
    dummy.teams_conn = false; dummy.teams_acc[0] = '\0'; dummy.teams_err[0] = '\0';
    dummy.nmeets = 0; dummy.ntasks = 0; dummy.nnotifs = 0;
    char line[280];
    uint32_t dl = millis() + 2400u;
    bool saw_end = false;
    while ((int32_t)(millis() - dl) < 0 && serial_read_line(line, sizeof(line), 300)) {
        if (is_end_line(line, id)) { saw_end = true; break; }
        if (line[0] && line[0] != '@') parse_comms_line(dummy, line);
    }
    if (!saw_end) return false;
    if (xSemaphoreTake(g_state_mutex, pdMS_TO_TICKS(80)) == pdTRUE) {
        g_app_state.teams_conn = dummy.teams_conn;
        memcpy(g_app_state.teams_acc, dummy.teams_acc, sizeof(dummy.teams_acc));
        memcpy(g_app_state.teams_err, dummy.teams_err, sizeof(dummy.teams_err));
        memcpy(g_app_state.meets, dummy.meets, sizeof(dummy.meets)); g_app_state.nmeets = dummy.nmeets;
        memcpy(g_app_state.tasks, dummy.tasks, sizeof(dummy.tasks)); g_app_state.ntasks = dummy.ntasks;
        memcpy(g_app_state.notifs, dummy.notifs, sizeof(dummy.notifs)); g_app_state.nnotifs = dummy.nnotifs;
        g_app_state.notif_cnt = dummy.nnotifs;
        g_app_state.state_rev++;
        xSemaphoreGive(g_state_mutex);
    }
    return true;
}

bool usb_fetch_clip(AppState &dummy) {
    uint32_t id = s_req_id++;
    int st = 0; bool is_bin = false; int32_t bl = 0;
    if (!send_req_wait_hdr(id, "GET", "/clip", nullptr, st, nullptr, 0, is_bin, bl) || st != 200) return false;
    dummy.nclip = 0;
    char line[220];
    uint32_t dl = millis() + 1800u;
    bool saw_end = false;
    while ((int32_t)(millis() - dl) < 0 && serial_read_line(line, sizeof(line), 250)) {
        if (is_end_line(line, id)) { saw_end = true; break; }
        if (line[0] && line[0] != '@') parse_clip_line(dummy, line);
    }
    if (!saw_end) return false;
    if (xSemaphoreTake(g_state_mutex, pdMS_TO_TICKS(80)) == pdTRUE) {
        g_app_state.nclip = dummy.nclip;
        memcpy(g_app_state.clips, dummy.clips, sizeof(dummy.clips));
        if (g_app_state.sel_clip >= g_app_state.nclip) g_app_state.sel_clip = 0;
        g_app_state.state_rev++;
        xSemaphoreGive(g_state_mutex);
    }
    return true;
}

static bool usb_fetch_pin_thumb(void) {
    uint32_t id = s_req_id++;
    int st = 0; bool is_bin = false; int32_t bl = 0;
    if (!send_req_wait_hdr(id, "GET", "/pin/art", nullptr, st, nullptr, 0, is_bin, bl)) return false;
    char line[320];
    if (st != 200 || !is_bin || bl != PIN_SRC_BYTES) {
        uint32_t dl = millis() + 1000u;
        while (millis() < dl && serial_read_line(line, sizeof(line), 150)) { if (is_end_line(line, id)) break; }
        return false;
    }
    g_pin_thumb_ready = false; // prevent UI from drawing partial pin image
    memset(g_pin_thumb, 0, PIN_THUMB_BYTES);
    uint8_t dec[240];
    size_t src_off = 0;
    uint32_t dl = millis() + 5000u;
    while (millis() < dl && serial_read_line(line, sizeof(line), 500)) {
        if (is_end_line(line, id)) break;
        if (strncmp(line, "@B ", 3) == 0) {
            size_t n = b64_decode_line(line + 3, dec, sizeof(dec));
            for (size_t i = 0; i < n && src_off < PIN_SRC_BYTES; i++, src_off++) {
                int y = (int)(src_off / 60);
                int bx = (int)(src_off % 60);
                if ((y & 1) == 0 && y < PIN_SRC_H) {
                    int dy = y >> 1;
                    uint8_t b = dec[i];
                    uint8_t *out_row = g_pin_thumb + dy * (PIN_THUMB_W / 8);
                    for (int k = 0; k < 8; k += 2) {
                        int dx = (bx * 8 + k) >> 1;
                        if ((b >> (7 - k)) & 1) out_row[dx >> 3] |= (uint8_t)(0x80 >> (dx & 7));
                    }
                }
            }
        }
    }
    if (src_off == PIN_SRC_BYTES) { g_pin_thumb_ready = true; return true; }
    return false;
}

bool usb_fetch_pin(AppState &dummy) {
    uint32_t id = s_req_id++;
    int st = 0; bool is_bin = false; int32_t bl = 0;
    if (!send_req_wait_hdr(id, "GET", "/pin", nullptr, st, nullptr, 0, is_bin, bl) || st != 200) return false;
    dummy.have_pin = false; dummy.pin_is_img = false; dummy.pin_rev = 0; dummy.pin_note[0] = '\0';
    char line[320];
    uint32_t dl = millis() + 2000u;
    bool saw_end = false;
    while ((int32_t)(millis() - dl) < 0 && serial_read_line(line, sizeof(line), 250)) {
        if (is_end_line(line, id)) { saw_end = true; break; }
        if (line[0] && line[0] != '@') parse_pin_line(dummy, line);
    }
    if (!saw_end) return false;
    if (dummy.pin_is_img && dummy.pin_rev != s_last_pin_rev) {
        if (usb_fetch_pin_thumb()) s_last_pin_rev = dummy.pin_rev;
    } else if (!dummy.pin_is_img) {
        g_pin_thumb_ready = false;
    }
    if (xSemaphoreTake(g_state_mutex, pdMS_TO_TICKS(80)) == pdTRUE) {
        g_app_state.have_pin = dummy.have_pin; g_app_state.pin_is_img = dummy.pin_is_img;
        g_app_state.pin_rev = dummy.pin_rev;
        memcpy(g_app_state.pin_note, dummy.pin_note, sizeof(dummy.pin_note));
        g_app_state.pin_seq++; g_app_state.state_rev++;
        xSemaphoreGive(g_state_mutex);
    }
    return true;
}
#else
void usb_link_init(void) {}
bool usb_link_is_active(void) { return false; }
bool usb_link_poll_handshake(void) { return false; }
void usb_link_send_hello(void) {}
bool usb_fetch_state(AppState &, bool) { return false; }
bool usb_fetch_pc(void) { return false; }
bool usb_fetch_now(void) { return false; }
bool usb_fetch_radar(AppState &) { return false; }
bool usb_fetch_news(AppState &, uint8_t) { return false; }
bool usb_fetch_stock_detail(AppState &, const char *, uint8_t) { return false; }
bool usb_fetch_comms(AppState &) { return false; }
bool usb_fetch_clip(AppState &) { return false; }
bool usb_fetch_pin(AppState &) { return false; }
bool usb_post_simple(const char *) { return false; }
#endif
