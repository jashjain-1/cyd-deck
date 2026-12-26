#include "settings_store.h"
#include "cyd_config.h"
#include <string.h>

#if __has_include("secrets.h")
#include "secrets.h"
#else
#include "secrets.example.h"
#endif

#if defined(ESP_PLATFORM) || defined(ARDUINO)
#include <Preferences.h>
#endif

static void copy_str(char *dst, size_t n, const char *src) {
    if (!dst || n == 0) return;
    if (!src) { dst[0] = '\0'; return; }
    size_t i = 0;
    while (src[i] && i + 1 < n) { dst[i] = src[i]; i++; }
    dst[i] = '\0';
}

void settings_load(DeviceSettings &out) {
    memset(&out, 0, sizeof(out));
    copy_str(out.wifi_ssid, sizeof(out.wifi_ssid), DEFAULT_WIFI_SSID);
    copy_str(out.wifi_pass, sizeof(out.wifi_pass), DEFAULT_WIFI_PASS);
    copy_str(out.hub_host, sizeof(out.hub_host), DEFAULT_HUB_HOST);
    copy_str(out.hub_fallback, sizeof(out.hub_fallback), DEFAULT_HUB_FALLBACK);
    out.hub_port = DEFAULT_HUB_PORT;
    copy_str(out.hub_token, sizeof(out.hub_token), DEFAULT_HUB_TOKEN);
    out.clock_24h = DEFAULT_CLOCK_24H ? 1 : 0;
    out.brightness = DEFAULT_BRIGHTNESS;

#if defined(ESP_PLATFORM) || defined(ARDUINO)
    Preferences p;
    if (p.begin("cyd_cfg", true)) {
        String s;
        if (p.isKey("ssid"))  { s = p.getString("ssid", ""); copy_str(out.wifi_ssid, sizeof(out.wifi_ssid), s.c_str()); }
        if (p.isKey("pass"))  { s = p.getString("pass", ""); copy_str(out.wifi_pass, sizeof(out.wifi_pass), s.c_str()); }
        if (p.isKey("host"))  { s = p.getString("host", ""); copy_str(out.hub_host, sizeof(out.hub_host), s.c_str()); }
        if (p.isKey("fb"))    { s = p.getString("fb", "");   copy_str(out.hub_fallback, sizeof(out.hub_fallback), s.c_str()); }
        if (p.isKey("port"))  { out.hub_port = p.getUShort("port", DEFAULT_HUB_PORT); }
        if (p.isKey("tok"))   { s = p.getString("tok", "");  copy_str(out.hub_token, sizeof(out.hub_token), s.c_str()); }
        if (p.isKey("c24"))   { out.clock_24h = p.getUChar("c24", out.clock_24h) ? 1 : 0; }
        if (p.isKey("br"))    { out.brightness = p.getUChar("br", out.brightness); }
        p.end();
    }
#endif
    if (out.brightness < 10) out.brightness = 10;
    if (out.brightness > 100) out.brightness = 100;
    if (out.hub_port == 0) out.hub_port = 8765;
}

bool settings_save(const DeviceSettings &cfg) {
#if defined(ESP_PLATFORM) || defined(ARDUINO)
    Preferences p;
    if (!p.begin("cyd_cfg", false)) return false;
    bool ok = true;
    ok = ok && (p.putString("ssid", cfg.wifi_ssid) > 0 || cfg.wifi_ssid[0] == '\0');
    ok = ok && (p.putString("pass", cfg.wifi_pass) > 0 || cfg.wifi_pass[0] == '\0');
    ok = ok && (p.putString("host", cfg.hub_host) > 0 || cfg.hub_host[0] == '\0');
    ok = ok && (p.putString("fb", cfg.hub_fallback) > 0 || cfg.hub_fallback[0] == '\0');
    ok = ok && (p.putUShort("port", cfg.hub_port) > 0);
    ok = ok && (p.putString("tok", cfg.hub_token) > 0 || cfg.hub_token[0] == '\0');
    ok = ok && (p.putUChar("c24", cfg.clock_24h ? 1 : 0) > 0);
    ok = ok && (p.putUChar("br", cfg.brightness < 10 ? 10 : (cfg.brightness > 100 ? 100 : cfg.brightness)) > 0);
    p.end();
    return ok;
#else
    (void)cfg;
    return true;
#endif
}
