#include "http_parser.h"
#include <stdlib.h>
#include <string.h>
#include <math.h>

static inline float safe_f(const char *s) {
    float v = (float)atof(s);
    return isfinite(v) ? v : 0.0f;
}

static inline int clamp_pct(int v) {
    return v < 0 ? 0 : (v > 100 ? 100 : v);
}

static void scpy(char *dst, size_t n, const char *src) {
    if (!dst || n == 0) return;
    if (!src) { dst[0] = '\0'; return; }
    size_t i = 0;
    for (size_t s = 0; src[s] && i + 1 < n; s++) {
        unsigned char c = (unsigned char)src[s];
        // Map UTF-8 middle dot (0xC2 0xB7) cleanly to ASCII separator for TFT_eSPI fonts
        if (c == 0xC2 && (unsigned char)src[s + 1] == 0xB7) {
            dst[i++] = '|';
            s++;
        } else if (c == 0xE2 && (unsigned char)src[s + 1] == 0x80) {
            unsigned char c2 = (unsigned char)src[s + 2];
            if (c2 == 0x93 || c2 == 0x94) { dst[i++] = '-'; s += 2; }      // en/em dash
            else if (c2 == 0x98 || c2 == 0x99) { dst[i++] = '\''; s += 2; } // curly single quotes
            else if (c2 == 0x9C || c2 == 0x9D) { dst[i++] = '"'; s += 2; }  // curly double quotes
            else if (c2 == 0xA6) { dst[i++] = '.'; s += 2; }                // ellipsis
            else if (c2) { s += 2; }
        } else if (c >= 0x20 && c < 0x7F) {
            dst[i++] = (char)c;
        }
    }
    dst[i] = '\0';
}

static int split_tsv(char *line, char *f[], int maxf) {
    int n = 0;
    char *p = line;
    while (n < maxf) {
        f[n++] = p;
        char *t = strchr(p, '\t');
        if (!t) break;
        *t = '\0';
        p = t + 1;
    }
    return n;
}

static int parse_csv_i8(const char *s, int8_t *out, int maxn) {
    int n = 0;
    const char *p = s;
    while (*p && n < maxn) {
        char *end = nullptr;
        long v = strtol(p, &end, 10);
        if (end == p) break;
        if (v < -127) v = -127;
        if (v > 127) v = 127;
        out[n++] = (int8_t)v;
        p = (*end == ',') ? (end + 1) : end;
    }
    return n;
}

static void parse_stock_row(StockQuote &q, char *f[], int n) {
    scpy(q.name, sizeof(q.name), f[1]);
    q.value = safe_f(f[2]);
    q.pct   = safe_f(f[3]);
    q.nspark = (uint8_t)parse_csv_i8(f[4], q.spark, MAX_SPARK);
    scpy(q.sym, sizeof(q.sym), (n >= 6 && f[5][0]) ? f[5] : f[1]);
    q.chg = (n >= 7) ? safe_f(f[6]) : (q.value * q.pct / 100.0f);
}

static void parse_pc_common(AppState &st, char *f[], int n) {
    if (strcmp(f[0], "clock") == 0 && n >= 4) {
        scpy(st.clock_s, sizeof(st.clock_s), f[1]);
        scpy(st.date_s,  sizeof(st.date_s),  f[2]);
        scpy(st.place,   sizeof(st.place),   f[3]);
    } else if (strcmp(f[0], "gpu") == 0 && n >= 9) {
        st.has_pc = true;
        scpy(st.gpu_name, sizeof(st.gpu_name), f[1]);
        st.gpu_temp      = (int16_t)atoi(f[2]);
        st.gpu_load      = (uint8_t)clamp_pct(atoi(f[3]));
        st.gpu_mem_used  = safe_f(f[4]);
        st.gpu_mem_total = safe_f(f[5]);
        st.gpu_power     = (int16_t)atoi(f[6]);
        st.gpu_clock     = (int16_t)atoi(f[7]);
        st.gpu_fan       = (uint8_t)clamp_pct(atoi(f[8]));
    } else if (strcmp(f[0], "cpu") == 0 && n >= 6) {
        st.has_pc = true;
        scpy(st.cpu_name, sizeof(st.cpu_name), f[1]);
        st.cpu_load    = (uint8_t)clamp_pct(atoi(f[2]));
        st.cpu_temp    = (int16_t)atoi(f[3]);
        st.cpu_cores   = (uint8_t)atoi(f[4]);
        st.cpu_threads = (uint8_t)atoi(f[5]);
    } else if (strcmp(f[0], "ram") == 0 && n >= 4) {
        st.ram_used  = safe_f(f[1]);
        st.ram_total = safe_f(f[2]);
        st.ram_pct   = (uint8_t)clamp_pct(atoi(f[3]));
    } else if (strcmp(f[0], "fps") == 0 && n >= 5) {
        st.fps      = (int16_t)atoi(f[1]);
        st.fps_low  = (int16_t)atoi(f[2]);
        st.latency  = safe_f(f[3]);
        st.frame_ms = safe_f(f[4]);
    } else if (strcmp(f[0], "misc") == 0 && n >= 5) {
        st.battery  = (uint8_t)clamp_pct(atoi(f[1]));
        st.ac       = (uint8_t)(atoi(f[2]) ? 1 : 0);
        st.disk_pct = (uint8_t)clamp_pct(atoi(f[3]));
        scpy(st.uptime, sizeof(st.uptime), f[4]);
    } else if (strcmp(f[0], "net") == 0 && n >= 4) {
        st.net_rx_mbps = safe_f(f[1]);
        st.net_tx_mbps = safe_f(f[2]);
        scpy(st.top_proc, sizeof(st.top_proc), f[3]);
    } else if (strcmp(f[0], "hw") == 0 && n >= 5) {
        st.disk_used_gb  = (uint16_t)atoi(f[3]);
        st.disk_total_gb = (uint16_t)atoi(f[4]);
    } else if (strcmp(f[0], "br") == 0 && n >= 2) {
        st.pc_bright = (int8_t)atoi(f[1]);
    } else if (strcmp(f[0], "pwr") == 0 && n >= 2) {
        scpy(st.pc_power_plan, sizeof(st.pc_power_plan), f[1]);
    } else if (strcmp(f[0], "aud") == 0 && n >= 2) {
        scpy(st.pc_audio_dev, sizeof(st.pc_audio_dev), f[1]);
    } else if (strcmp(f[0], "lock") == 0 && n >= 2) {
        st.pc_locked = (uint8_t)(atoi(f[1]) ? 1 : 0);
    } else if (strcmp(f[0], "mic") == 0 && n >= 3) {
        st.mic_muted = (uint8_t)(atoi(f[1]) ? 1 : 0);
        st.spk_muted = (uint8_t)(atoi(f[2]) ? 1 : 0);
    } else if (strcmp(f[0], "ncnt") == 0 && n >= 2) {
        st.notif_cnt = (uint8_t)atoi(f[1]);
    } else if (strcmp(f[0], "call") == 0) {
        if (n >= 5 && f[1][0]) {
            st.call_active = true;
            scpy(st.call_id,     sizeof(st.call_id),     f[1]);
            scpy(st.call_app,    sizeof(st.call_app),    f[2]);
            scpy(st.call_caller, sizeof(st.call_caller), f[3]);
            scpy(st.call_status, sizeof(st.call_status), f[4]);
        } else {
            st.call_active = false;
        }
    } else if (strcmp(f[0], "job") == 0 && n >= 2) {
        scpy(st.job_banner, sizeof(st.job_banner), f[1]);
    } else if (strcmp(f[0], "updated") == 0 && n >= 2) {
        st.hub_updated_epoch = (uint32_t)strtoul(f[1], nullptr, 10);
    }
}

void parse_pc_line(AppState &st, char *line) {
    char *f[10];
    int n = split_tsv(line, f, 10);
    if (n < 1) return;
    parse_pc_common(st, f, n);
}

void parse_state_line(AppState &st, char *line) {
    char *f[12];
    int n = split_tsv(line, f, 12);
    if (n < 1) return;

    if (strcmp(f[0], "cfg") == 0 && n >= 3) {
        scpy(st.wind_unit, sizeof(st.wind_unit), f[1]);
        st.clock_24h = (uint8_t)(atoi(f[2]) ? 1 : 0);
    } else if (strcmp(f[0], "weather") == 0 && n >= 10) {
        st.has_weather = true;
        st.temp   = (int16_t)atoi(f[1]);
        st.feels  = (int16_t)atoi(f[2]);
        st.hum    = (uint8_t)atoi(f[3]);
        st.wind   = (int16_t)atoi(f[4]);
        st.is_day = (uint8_t)(atoi(f[5]) ? 1 : 0);
        scpy(st.cond,    sizeof(st.cond),    f[6]);
        scpy(st.desc,    sizeof(st.desc),    f[7]);
        scpy(st.sunrise, sizeof(st.sunrise), f[8]);
        scpy(st.sunset,  sizeof(st.sunset),  f[9]);
    } else if (strcmp(f[0], "wxtra") == 0 && n >= 4) {
        st.uv_idx = (uint8_t)atoi(f[1]);
        scpy(st.wind_dir, sizeof(st.wind_dir), f[2]);
        st.wind_gust = (int16_t)atoi(f[3]);
    } else if (strcmp(f[0], "day") == 0 && n >= 6 && st.ndays < 4) {
        DayForecast &d = st.days[st.ndays++];
        scpy(d.label, sizeof(d.label), f[1]);
        scpy(d.cond,  sizeof(d.cond),  f[2]);
        d.lo   = (int16_t)atoi(f[3]);
        d.hi   = (int16_t)atoi(f[4]);
        d.rain = (uint8_t)atoi(f[5]);
    } else if (strcmp(f[0], "air") == 0 && n >= 3) {
        st.has_air = true;
        st.pm25 = (int16_t)atoi(f[1]);
        scpy(st.air_desc, sizeof(st.air_desc), f[2]);
    } else if (strcmp(f[0], "mkt") == 0 && n >= 2) {
        scpy(st.mkt_state, sizeof(st.mkt_state), f[1]);
    } else if (strcmp(f[0], "idx") == 0 && n >= 5 && st.nidx < MAX_IDX) {
        parse_stock_row(st.idx[st.nidx++], f, n);
    } else if (strcmp(f[0], "stk") == 0 && n >= 5 && st.nstk < MAX_STK) {
        parse_stock_row(st.stk[st.nstk++], f, n);
    } else if (strcmp(f[0], "win") == 0 && n >= 5 && st.nwin < MAX_MOV) {
        parse_stock_row(st.win[st.nwin++], f, n);
    } else if (strcmp(f[0], "lose") == 0 && n >= 5 && st.nlose < MAX_MOV) {
        parse_stock_row(st.lose[st.nlose++], f, n);
    } else if (strcmp(f[0], "cal") == 0 && n >= 3 && st.ncal < MAX_CAL) {
        scpy(st.cal[st.ncal].time,  sizeof(st.cal[st.ncal].time),  f[1]);
        scpy(st.cal[st.ncal].title, sizeof(st.cal[st.ncal].title), f[2]);
        st.ncal++;
    } else {
        parse_pc_common(st, f, n);
    }
}

void parse_now_line(AppState &st, char *line, uint32_t now_ms) {
    char *f[8];
    int n = split_tsv(line, f, 8);
    if (n < 1) return;
    if (strcmp(f[0], "rev") == 0 && n >= 2) {
        st.music_rev = atoi(f[1]);
        st.music_valid = true;
    } else if (strcmp(f[0], "state") == 0 && n >= 2) {
        scpy(st.m_state, sizeof(st.m_state), f[1]);
        st.music_valid = true;
    } else if (strcmp(f[0], "title") == 0 && n >= 2) {
        scpy(st.m_title, sizeof(st.m_title), f[1]);
    } else if (strcmp(f[0], "artist") == 0 && n >= 2) {
        scpy(st.m_artist, sizeof(st.m_artist), f[1]);
    } else if (strcmp(f[0], "album") == 0 && n >= 2) {
        scpy(st.m_album, sizeof(st.m_album), f[1]);
    } else if (strcmp(f[0], "app") == 0 && n >= 2) {
        scpy(st.m_app, sizeof(st.m_app), f[1]);
    } else if (strcmp(f[0], "pos") == 0 && n >= 2) {
        st.m_pos = atoi(f[1]);
        st.m_pos_sample_ms = now_ms;
    } else if (strcmp(f[0], "dur") == 0 && n >= 2) {
        st.m_dur = atoi(f[1]);
    } else if (strcmp(f[0], "vol") == 0 && n >= 2) {
        int v = atoi(f[1]);
        st.m_vol = (uint8_t)(v < 0 ? 0 : (v > 100 ? 100 : v));
    } else if (strcmp(f[0], "art") == 0) {
        if (n >= 3 && f[1][0]) {
            scpy(st.m_art_id, sizeof(st.m_art_id), f[1]);
            st.m_art_rev = atoi(f[2]);
            st.have_art = true;
        } else {
            st.m_art_id[0] = '\0';
            st.m_art_rev = 0;
            st.have_art = false;
        }
    } else if (strcmp(f[0], "mic") == 0 && n >= 3) {
        st.mic_muted = (uint8_t)(atoi(f[1]) ? 1 : 0);
        st.spk_muted = (uint8_t)(atoi(f[2]) ? 1 : 0);
    } else if (strcmp(f[0], "call") == 0) {
        if (n >= 5 && f[1][0]) {
            st.call_active = true;
            scpy(st.call_id,     sizeof(st.call_id),     f[1]);
            scpy(st.call_app,    sizeof(st.call_app),    f[2]);
            scpy(st.call_caller, sizeof(st.call_caller), f[3]);
            scpy(st.call_status, sizeof(st.call_status), f[4]);
        } else {
            st.call_active = false;
        }
    }
}

void parse_comms_line(AppState &st, char *line) {
    char *f[8];
    int n = split_tsv(line, f, 8);
    if (n < 1) return;
    if (strcmp(f[0], "teams_conn") == 0 && n >= 3) {
        st.teams_conn = (atoi(f[1]) != 0);
        scpy(st.teams_acc, sizeof(st.teams_acc), f[2]);
        scpy(st.teams_err, sizeof(st.teams_err), (n >= 4) ? f[3] : "");
    } else if (strcmp(f[0], "deck") == 0 && n >= 3) {
        st.mic_muted = (uint8_t)(atoi(f[1]) ? 1 : 0);
        st.spk_muted = (uint8_t)(atoi(f[2]) ? 1 : 0);
    } else if (strcmp(f[0], "meet") == 0 && n >= 4 && st.nmeets < MAX_MEETS) {
        CalEntry &m = st.meets[st.nmeets++];
        scpy(m.time,  sizeof(m.time),  f[1]);
        scpy(m.title, sizeof(m.title), f[2]);
        m.online = (atoi(f[3]) != 0);
    } else if (strcmp(f[0], "task") == 0 && n >= 4 && st.ntasks < MAX_TASKS) {
        TaskEntry &t = st.tasks[st.ntasks++];
        scpy(t.kind,  sizeof(t.kind),  f[1]);
        scpy(t.title, sizeof(t.title), f[2]);
        scpy(t.due,   sizeof(t.due),   f[3]);
    } else if (strcmp(f[0], "notif") == 0 && n >= 7 && st.nnotifs < MAX_NOTIF) {
        NotifEntry &ne = st.notifs[st.nnotifs++];
        scpy(ne.id,    sizeof(ne.id),    f[1]);
        scpy(ne.app,   sizeof(ne.app),   f[2]);
        scpy(ne.title, sizeof(ne.title), f[3]);
        scpy(ne.body,  sizeof(ne.body),  f[4]);
        scpy(ne.age,   sizeof(ne.age),   f[5]);
        ne.is_call = (atoi(f[6]) != 0);
    } else if (strcmp(f[0], "call") == 0 && n >= 5 && f[1][0]) {
        st.call_active = true;
        scpy(st.call_id,     sizeof(st.call_id),     f[1]);
        scpy(st.call_app,    sizeof(st.call_app),    f[2]);
        scpy(st.call_caller, sizeof(st.call_caller), f[3]);
        scpy(st.call_status, sizeof(st.call_status), f[4]);
    }
}

void parse_clip_line(AppState &st, char *line) {
    char *f[4];
    int n = split_tsv(line, f, 4);
    if (n >= 3 && strcmp(f[0], "clip") == 0) {
        char *end = nullptr;
        long idx = strtol(f[1], &end, 10);
        if (end == f[1] || *end != '\0' || idx < 0 || idx >= MAX_CLIPS) return; // strict index check
        scpy(st.clips[idx], sizeof(st.clips[idx]), f[2]);
        if (idx + 1 > st.nclip) st.nclip = (uint8_t)(idx + 1);
    }
}

void parse_pin_line(AppState &st, char *line) {
    char *f[3];
    int n = split_tsv(line, f, 3);
    if (n < 2) return;
    if (strcmp(f[0], "rev") == 0) {
        st.pin_rev = atoi(f[1]);
        st.have_pin = (st.pin_rev > 0);
    } else if (strcmp(f[0], "mode") == 0) {
        st.pin_is_img = (strcmp(f[1], "img") == 0);
    } else if (strcmp(f[0], "text") == 0) {
        scpy(st.pin_note, sizeof(st.pin_note), f[1]);
        if (st.pin_note[0]) st.have_pin = true;
    }
}

void parse_news_line(AppState &st, char *line) {
    char *f[6];
    int n = split_tsv(line, f, 6);
    if (n >= 5 && strcmp(f[0], "item") == 0 && st.nnews < MAX_NEWS) {
        NewsEntry &it = st.news[st.nnews++];
        scpy(it.source,  sizeof(it.source),  f[1]);
        scpy(it.age,     sizeof(it.age),     f[2]);
        scpy(it.title,   sizeof(it.title),   f[3]);
        scpy(it.summary, sizeof(it.summary), f[4]);
    }
}

void parse_radar_line(AppState &st, char *line) {
    char *f[18];
    int n = split_tsv(line, f, 18);
    if (n >= 2 && strcmp(f[0], "updated") == 0) {
        st.radar_updated = (uint32_t)strtoul(f[1], nullptr, 10);
        st.radar_valid = true;
        return;
    }
    if (n >= 11 && strcmp(f[0], "ac") == 0 && st.naircraft < MAX_AC) {
        Aircraft &a = st.aircraft[st.naircraft++];
        scpy(a.callsign, sizeof(a.callsign), f[1]);
        a.alt     = atoi(f[4]);
        a.spd     = (int16_t)atoi(f[5]);
        a.track   = (int16_t)atoi(f[6]);
        a.dist    = safe_f(f[7]);
        a.bearing = (int16_t)atoi(f[8]);
        scpy(a.typ,    sizeof(a.typ),    f[9]);
        scpy(a.squawk, sizeof(a.squawk), f[10]);
        a.vs = (n >= 12) ? (int16_t)atoi(f[11]) : 0;
        if (n >= 14) {
            scpy(a.origin, sizeof(a.origin), f[12]);
            scpy(a.dest,   sizeof(a.dest),   f[13]);
        }
        int pv = (n >= 17) ? atoi(f[16]) : 0;
        a.prog = (uint8_t)(pv < 0 ? 0 : (pv > 100 ? 100 : pv));
        st.radar_valid = true;
    }
}

void parse_stock_line(AppState &st, char *line) {
    char *f[6];
    int n = split_tsv(line, f, 6);
    if (n < 2) return;
    StockDetail &d = st.detail;
    if (strcmp(f[0], "name") == 0)       scpy(d.name, sizeof(d.name), f[1]);
    else if (strcmp(f[0], "sym") == 0)   scpy(d.sym, sizeof(d.sym), f[1]);
    else if (strcmp(f[0], "price") == 0) d.price = safe_f(f[1]);
    else if (strcmp(f[0], "prev_close") == 0) d.prev_close = safe_f(f[1]);
    else if (strcmp(f[0], "open") == 0)  d.open = safe_f(f[1]);
    else if (strcmp(f[0], "high") == 0)  d.high = safe_f(f[1]);
    else if (strcmp(f[0], "low") == 0)   d.low = safe_f(f[1]);
    else if (strcmp(f[0], "pct") == 0)   d.pct = safe_f(f[1]);
    else if (strcmp(f[0], "chg") == 0)   d.chg = safe_f(f[1]);
    else if (strcmp(f[0], "vol") == 0)   d.vol = safe_f(f[1]);
    else if (strcmp(f[0], "range_hi") == 0) d.range_hi = safe_f(f[1]);
    else if (strcmp(f[0], "range_lo") == 0) d.range_lo = safe_f(f[1]);
    else if (strcmp(f[0], "prev_pt") == 0)  {
        int pv = atoi(f[1]);
        d.prev_pt = (int8_t)(pv < -1 ? -1 : (pv > 100 ? 100 : pv));
    }
    else if (strcmp(f[0], "pts") == 0) {
        int8_t tmp[48];
        int cnt = parse_csv_i8(f[1], tmp, 48);
        for (int i = 0; i < cnt; i++) d.pts[i] = (uint8_t)(tmp[i] < 0 ? 0 : (tmp[i] > 100 ? 100 : tmp[i]));
        d.npts = (uint8_t)cnt;
        d.valid = (cnt > 1);
    } else if (strcmp(f[0], "labels") == 0) {
        for (int i = 0; i < 3; i++) scpy(d.labels[i], sizeof(d.labels[i]), (i + 1 < n) ? f[i + 1] : "");
    }
}
