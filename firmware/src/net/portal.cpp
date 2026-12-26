#include "portal.h"
#include "cyd_config.h"
#include "board/settings_store.h"
#include "board/board_hal.h"
#include "touch/calibration.h"

#if defined(ESP_PLATFORM) || defined(ARDUINO)
#include <Arduino.h>
#include <WiFi.h>
#include <WebServer.h>
#include <DNSServer.h>

static WebServer *s_srv = nullptr;
static DNSServer *s_dns = nullptr;
static bool s_active = false;

static const char kPortalHtml[] PROGMEM = R"HTML(<!doctype html>
<html><head><meta name="viewport" content="width=device-width,initial-scale=1">
<title>CYD Desk Setup</title>
<style>
body{margin:0;padding:18px;font-family:-apple-system,system-ui,sans-serif;background:#080d1a;color:#f3f6fb}
.card{max-width:420px;margin:auto;background:rgba(255,255,255,.07);border:1px solid rgba(255,255,255,.18);border-radius:18px;padding:20px}
h1{font-size:20px;margin:0 0 14px;font-weight:600}
label{display:block;font-size:12px;color:#9eb0c8;margin:10px 0 4px}
input,select{width:100%;box-sizing:border-box;padding:10px 12px;border-radius:10px;border:1px solid rgba(255,255,255,.2);background:rgba(0,0,0,.35);color:#fff;font-size:15px}
.row{display:flex;gap:10px}.row>div{flex:1}
button{width:100%;margin-top:16px;padding:12px;border:0;border-radius:12px;background:#38bdf8;color:#05101c;font-size:15px;font-weight:700}
.alt{background:rgba(255,255,255,.12);color:#fff;margin-top:8px}
</style></head><body><div class="card"><h1>CYD Desk Setup</h1>
<form method="POST" action="/save">
<label>Wi-Fi SSID</label><input name="ssid" value="%SSID%" required>
<label>Wi-Fi Password</label><input name="pass" type="password" value="%PASS%">
<label>PC Hub Host / IP</label><input name="host" value="%HOST%" required>
<div class="row"><div><label>Fallback IP</label><input name="fb" value="%FB%"></div>
<div><label>Port</label><input name="port" type="number" value="%PORT%"></div></div>
<label>Hub Token</label><input name="tok" value="%TOK%">
<div class="row"><div><label>Clock</label><select name="c24">
<option value="1" %S24%>24-hour</option><option value="0" %S12%>12-hour</option></select></div>
<div><label>Brightness (%)</label><input name="br" type="number" min="10" max="100" value="%BR%"></div></div>
<button type="submit">Save &amp; Reboot</button>
</form>
<form method="POST" action="/recal"><button class="alt" type="submit">Reset Touch Calibration</button></form>
</div></body></html>)HTML";

static void html_esc(String &out, const char *s) {
    for (; s && *s; s++) {
        if (*s == '&') out += "&amp;";
        else if (*s == '"') out += "&quot;";
        else if (*s == '<') out += "&lt;";
        else if (*s == '>') out += "&gt;";
        else out += *s;
    }
}

static void handle_root() {
    DeviceSettings cfg;
    settings_load(cfg);
    String html = FPSTR(kPortalHtml);
    String e;
    e = ""; html_esc(e, cfg.wifi_ssid);    html.replace("%SSID%", e);
    html.replace("%PASS%", ""); // Never expose saved Wi-Fi password on open SoftAP
    e = ""; html_esc(e, cfg.hub_host);     html.replace("%HOST%", e);
    e = ""; html_esc(e, cfg.hub_fallback); html.replace("%FB%", e);
    html.replace("%PORT%", String(cfg.hub_port));
    html.replace("%TOK%", "");  // Never expose saved auth token on open SoftAP
    html.replace("%S24%", cfg.clock_24h ? "selected" : "");
    html.replace("%S12%", cfg.clock_24h ? "" : "selected");
    html.replace("%BR%", String(cfg.brightness));
    s_srv->send(200, "text/html", html);
}

static void cp_arg(char *dst, size_t n, const char *key) {
    if (!s_srv->hasArg(key)) return;
    String v = s_srv->arg(key);
    v.trim();
    size_t i = 0;
    while (i + 1 < n && i < v.length()) { dst[i] = v[i]; i++; }
    dst[i] = '\0';
}

static void cp_arg_if_set(char *dst, size_t n, const char *key) {
    if (!s_srv->hasArg(key)) return;
    String v = s_srv->arg(key);
    v.trim();
    if (v.length() == 0) return; // Blank preserves existing secret
    size_t i = 0;
    while (i + 1 < n && i < v.length()) { dst[i] = v[i]; i++; }
    dst[i] = '\0';
}

static void handle_save() {
    DeviceSettings cfg;
    settings_load(cfg);
    cp_arg(cfg.wifi_ssid, sizeof(cfg.wifi_ssid), "ssid");
    cp_arg_if_set(cfg.wifi_pass, sizeof(cfg.wifi_pass), "pass");
    cp_arg(cfg.hub_host, sizeof(cfg.hub_host), "host");
    cp_arg(cfg.hub_fallback, sizeof(cfg.hub_fallback), "fb");
    if (s_srv->hasArg("port")) {
        int p = s_srv->arg("port").toInt();
        if (p > 0 && p < 65536) cfg.hub_port = (uint16_t)p;
    }
    cp_arg_if_set(cfg.hub_token, sizeof(cfg.hub_token), "tok");
    if (s_srv->hasArg("c24")) cfg.clock_24h = (uint8_t)(s_srv->arg("c24").toInt() ? 1 : 0);
    if (s_srv->hasArg("br")) {
        int b = s_srv->arg("br").toInt();
        if (b < 10) b = 10;
        if (b > 100) b = 100;
        cfg.brightness = (uint8_t)b;
    }
    settings_save(cfg);
    s_srv->send(200, "text/html", "<body style='background:#080d1a;color:#fff;font-family:sans-serif;padding:30px'>Saved. Rebooting...</body>");
    delay(450);
    board_reboot();
}

static void handle_recal() {
    touch_cal_erase_nvs();
    s_srv->send(200, "text/html", "<body style='background:#080d1a;color:#fff;font-family:sans-serif;padding:30px'>Calibration cleared. Rebooting...</body>");
    delay(450);
    board_reboot();
}

void portal_start(void) {
    if (s_active) return;
    WiFi.disconnect(true);
    WiFi.mode(WIFI_AP);
    WiFi.softAP(SETUP_AP_SSID, SETUP_AP_PASS);
    delay(150);
    s_dns = new DNSServer();
    s_dns->start(53, "*", WiFi.softAPIP());
    s_srv = new WebServer(80);
    s_srv->on("/", HTTP_GET, handle_root);
    s_srv->on("/save", HTTP_POST, handle_save);
    s_srv->on("/recal", HTTP_POST, handle_recal);
    s_srv->onNotFound(handle_root);
    s_srv->begin();
    s_active = true;
}

void portal_stop(void) {
    if (!s_active) return;
    if (s_srv) { s_srv->stop(); delete s_srv; s_srv = nullptr; }
    if (s_dns) { s_dns->stop(); delete s_dns; s_dns = nullptr; }
    WiFi.softAPdisconnect(true);
    s_active = false;
}

void portal_handle(void) {
    if (!s_active) return;
    if (s_dns) s_dns->processNextRequest();
    if (s_srv) s_srv->handleClient();
}

bool portal_is_active(void) { return s_active; }
#else
void portal_start(void) {}
void portal_stop(void) {}
void portal_handle(void) {}
bool portal_is_active(void) { return false; }
#endif
