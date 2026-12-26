#pragma once
#include <stdint.h>
#include <stdbool.h>
#include "cyd_config.h"

#if defined(ESP_PLATFORM) || defined(ARDUINO)
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/queue.h>
#endif

// All dashboard pages & modal overlays
enum DeskPage : uint8_t {
    PAGE_HOME = 0,
    PAGE_MARKETS,
    PAGE_RADAR,
    PAGE_MUSIC,
    PAGE_PC,
    PAGE_MORE,
    PAGE_WEATHER,
    PAGE_STOCK_DETAIL,
    PAGE_NEWS_READER,
    PAGE_COMMS,
    PAGE_TIMER,
    PAGE_CLIP,
    PAGE_PIN,
    PAGE_SETTINGS,
    PAGE_STANDBY,
    PAGE_SETUP_PORTAL,
    PAGE_CALIBRATE
};

// Command types sent non-blockingly from UI task -> Net task
enum CmdType : uint8_t {
    CMD_REFRESH = 1,
    CMD_OPEN_DETAIL,
    CMD_NEWS_CAT,
    CMD_MUSIC_PLAYPAUSE,
    CMD_MUSIC_NEXT,
    CMD_MUSIC_PREV,
    CMD_MUSIC_SEEK,
    CMD_MUSIC_VOL,
    CMD_MUSIC_MUTE,
    CMD_DECK_MIC_MUTE,
    CMD_DECK_SPK_MUTE,
    CMD_DECK_LOCK,
    CMD_DECK_DISPLAY_SLEEP,
    CMD_DECK_FOCUS,
    CMD_DECK_POWER,
    CMD_DECK_AUDIO,
    CMD_DECK_BRIGHTNESS,
    CMD_DECK_PIN_CLIP,
    CMD_DECK_SHORTCUT,
    CMD_DECK_LAUNCH,
    CMD_DECK_JOB_CLEAR,
    CMD_CALL_ACCEPT,
    CMD_CALL_DECLINE,
    CMD_CALL_HANGUP,
    CMD_CALL_MIC_MUTE,
    CMD_NOTIF_DISMISS,
    CMD_NOTIF_CLEAR_ALL,
    CMD_FETCH_COMMS,
    CMD_FETCH_CLIP,
    CMD_FETCH_PIN,
    CMD_FETCH_RADAR,
    CMD_START_PORTAL
};

struct NetCmd {
    CmdType type;
    int32_t value;
    char arg[32];
};

enum TouchEvtType : uint8_t {
    TEVT_DOWN = 1,
    TEVT_MOVE,
    TEVT_UP
};

struct TouchEvent {
    TouchEvtType type;
    int16_t x;
    int16_t y;
};

#define MAX_SPARK 14
#define MAX_IDX   4
#define MAX_STK   8
#define MAX_MOV   10
#define MAX_NEWS  8
#define MAX_AC    18
#define MAX_CAL   6
#define MAX_MEETS 8
#define MAX_TASKS 8
#define MAX_NOTIF 8
#define MAX_CLIPS 4
#define PIN_THUMB_W 240
#define PIN_THUMB_H 150
#define PIN_THUMB_BYTES ((PIN_THUMB_W / 8) * PIN_THUMB_H) // 4500 B

struct StockQuote {
    char name[18];
    char sym[18];
    float value;
    float chg;
    float pct;
    int8_t spark[MAX_SPARK];
    uint8_t nspark;
};

struct StockDetail {
    bool valid;
    bool loading;
    bool failed;
    uint8_t range; // 0=1d, 1=1w, 2=1m, 3=1y
    char name[32];
    char sym[20];
    float price;
    float prev_close;
    float open;
    float high;
    float low;
    float pct;
    float chg;
    float vol;
    float range_lo;
    float range_hi;
    int8_t prev_pt;
    uint8_t pts[48];
    uint8_t npts;
    char labels[3][12];
};

struct NewsEntry {
    char source[20];
    char age[8];
    char title[112];
    char summary[168];
};

struct Aircraft {
    char callsign[10];
    char typ[8];
    char squawk[6];
    char origin[5];
    char dest[5];
    float dist;
    int16_t bearing;
    int16_t track;
    int32_t alt;
    int16_t spd;
    int16_t vs;
    uint8_t prog;
};

struct DayForecast {
    char label[10];
    char cond[12];
    int16_t lo;
    int16_t hi;
    uint8_t rain;
};

struct CalEntry {
    char time[12];
    char title[40];
    bool online;
};

struct TaskEntry {
    char kind[10];
    char title[44];
    char due[16];
};

struct NotifEntry {
    char id[12];
    char app[18];
    char title[44];
    char body[68];
    char age[8];
    bool is_call;
};

struct AppState {
    // Link & diagnostics
    bool wifi_up;
    bool hub_online;
    bool use_fallback;
    int8_t wifi_rssi;
    char ip_str[18];
    char hub_err[32];
    uint32_t last_hub_ok_ms;
    uint32_t hub_updated_epoch;

    // Clock & config
    char clock_s[12];
    char date_s[22];
    char place[24];
    char wind_unit[8];
    uint8_t clock_24h;

    // Weather
    bool has_weather;
    int16_t temp;
    int16_t feels;
    uint8_t hum;
    int16_t wind;
    int16_t wind_gust;
    char wind_dir[6];
    uint8_t uv_idx;
    uint8_t is_day;
    char cond[12];
    char desc[24];
    char sunrise[8];
    char sunset[8];
    DayForecast days[4];
    uint8_t ndays;
    bool has_air;
    int16_t pm25;
    char air_desc[14];

    // Markets
    char mkt_state[12];
    StockQuote idx[MAX_IDX];
    uint8_t nidx;
    StockQuote stk[MAX_STK];
    uint8_t nstk;
    StockQuote win[MAX_MOV];
    uint8_t nwin;
    StockQuote lose[MAX_MOV];
    uint8_t nlose;
    StockDetail detail;

    // News
    NewsEntry news[MAX_NEWS];
    uint8_t nnews;
    uint8_t news_cat; // 0..5
    bool news_loading;
    bool news_failed;

    // Radar
    Aircraft aircraft[MAX_AC];
    uint8_t naircraft;
    bool radar_valid;
    uint32_t radar_updated;

    // Calendar & Comms
    CalEntry cal[MAX_CAL];
    uint8_t ncal;
    bool teams_conn;
    char teams_acc[32];
    char teams_err[40];
    CalEntry meets[MAX_MEETS];
    uint8_t nmeets;
    TaskEntry tasks[MAX_TASKS];
    uint8_t ntasks;
    NotifEntry notifs[MAX_NOTIF];
    uint8_t nnotifs;
    uint8_t notif_cnt;

    // PC Telemetry & Deck
    bool has_pc;
    char gpu_name[28];
    int16_t gpu_temp;
    uint8_t gpu_load;
    float gpu_mem_used;
    float gpu_mem_total;
    int16_t gpu_power;
    int16_t gpu_clock;
    uint8_t gpu_fan;
    char cpu_name[24];
    uint8_t cpu_load;
    int16_t cpu_temp;
    uint8_t cpu_cores;
    uint8_t cpu_threads;
    float ram_used;
    float ram_total;
    uint8_t ram_pct;
    int16_t fps;
    int16_t fps_low;
    float latency;
    float frame_ms;
    uint8_t battery;
    uint8_t ac;
    uint8_t disk_pct;
    uint16_t disk_used_gb;
    uint16_t disk_total_gb;
    char uptime[14];
    float net_rx_mbps;
    float net_tx_mbps;
    char top_proc[22];
    int8_t pc_bright;
    uint8_t pc_locked;
    char pc_power_plan[16];
    char pc_audio_dev[24];
    char job_banner[48];

    // Music
    bool music_valid;
    int32_t music_rev;
    char m_state[12];
    char m_title[56];
    char m_artist[48];
    char m_album[40];
    char m_app[20];
    int32_t m_pos;
    int32_t m_dur;
    uint32_t m_pos_sample_ms;
    uint8_t m_vol;
    uint8_t mic_muted;
    uint8_t spk_muted;
    char m_art_id[12];
    int32_t m_art_rev;
    bool have_art;
    uint32_t art_seq;

    // Call
    bool call_active;
    char call_id[12];
    char call_app[20];
    char call_caller[36];
    char call_status[12];

    // Clipboard + QR
    uint8_t nclip;
    uint8_t sel_clip;
    char clips[MAX_CLIPS][120];

    // Pinned reference
    bool have_pin;
    bool pin_is_img;
    int32_t pin_rev;
    char pin_note[240];
    uint32_t pin_seq;

    // Focus timer (owned by UI task, mirrored here)
    int16_t timer_preset;
    int16_t timer_left;
    bool timer_running;
    bool timer_done_alert;

    // Monotonic data revision bumped on every meaningful state update
    uint32_t state_rev;
};

// Static external media/pin buffers (avoids copying 23 KB on every snapshot)
extern uint16_t g_album_art[ART_SIZE * ART_SIZE];
extern uint8_t  g_pin_thumb[PIN_THUMB_BYTES];
extern volatile bool g_album_art_ready;
extern volatile bool g_pin_thumb_ready;

// Shared active page hint for viewer-aware polling on Core 0
extern volatile uint8_t g_active_page;
extern volatile bool g_portal_requested;
extern volatile uint8_t g_cal_requested;

// RTOS supervisor heartbeats (ms)
extern volatile uint32_t g_ui_heartbeat_ms;
extern volatile uint32_t g_net_heartbeat_ms;
extern volatile uint32_t g_touch_heartbeat_ms;

// Optimistic unison hold deadlines (prevents stale polls overwriting fresh taps)
extern volatile uint32_t g_hold_vol_until_ms;
extern volatile uint32_t g_hold_brt_until_ms;
extern volatile uint32_t g_hold_seek_until_ms;
extern volatile uint32_t g_hold_mic_until_ms;
extern volatile uint32_t g_hold_spk_until_ms;
extern volatile uint32_t g_hold_play_until_ms;

#if defined(ESP_PLATFORM) || defined(ARDUINO)
extern SemaphoreHandle_t g_spi_bus_mutex;
extern SemaphoreHandle_t g_state_mutex;
extern SemaphoreHandle_t g_art_mutex;
extern QueueHandle_t     g_cmd_queue;
extern QueueHandle_t     g_touch_queue;
#endif

extern AppState g_app_state;

inline bool enqueue_cmd(CmdType type, int32_t value = 0, const char *arg = nullptr) {
#if defined(ESP_PLATFORM) || defined(ARDUINO)
    if (!g_cmd_queue) return false;
    NetCmd cmd{};
    cmd.type = type;
    cmd.value = value;
    if (arg) {
        size_t i = 0;
        while (arg[i] && i < sizeof(cmd.arg) - 1) { cmd.arg[i] = arg[i]; i++; }
        cmd.arg[i] = '\0';
    }
    return xQueueSend(g_cmd_queue, &cmd, 0) == pdTRUE;
#else
    (void)type; (void)value; (void)arg;
    return true;
#endif
}

static const char *const kNewsCats[6]   = {"business", "auto", "markets", "tech", "macro", "global"};
static const char *const kNewsTitles[6] = {"Business", "Auto", "Markets", "Tech", "Macro", "Global"};
