// kt3hub: zero-crate PC companion for the KT3 e-ink dashboard.
//
//  * Kindle API (token)   : GET /state, GET /stock?sym=&range=1d|1w|1m|1y
//  * Companion web UI     : http://127.0.0.1:8766/  (edit location, units, up to 10 stocks, ...)
//  * Data fallbacks       : Open-Meteo -> wttr.in, Yahoo spark -> Yahoo chart (query2), disk cache
//  * Transport fallbacks  : curl.exe -> PowerShell Invoke-WebRequest
//
// Build: cargo build --release  -> target/release/kt3hub.exe

use std::collections::HashMap;
use std::env;
use std::fs;
use std::io::{Read, Write};
use std::net::{TcpListener, TcpStream};
use std::path::PathBuf;
use std::process::Command;
use std::sync::atomic::{AtomicI64, Ordering};
use std::sync::{Arc, Mutex, OnceLock};

static LAST_CLIENT_EPOCH: AtomicI64 = AtomicI64::new(0);
static LAST_PC_VIEW_EPOCH: AtomicI64 = AtomicI64::new(0);

fn fnv1a_etag(bytes: &[u8]) -> String {
    let mut h: u64 = 0xcbf29ce484222325;
    for &b in bytes {
        h ^= b as u64;
        h = h.wrapping_mul(0x100000001b3);
    }
    format!("\"{:016x}\"", h)
}
use std::thread;
use std::time::{Duration, SystemTime, UNIX_EPOCH};

mod win_bridge;
mod teams;

use win_bridge::WinBridge;
use teams::TeamsHub;

#[cfg(windows)]
pub(crate) const CURL: &str = "curl.exe";
#[cfg(not(windows))]
pub(crate) const CURL: &str = "curl";
pub(crate) const DAYS: [&str; 7] = ["Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"];
pub(crate) const MONTHS: [&str; 12] = ["Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"];
const MAX_STOCKS: usize = 10;

fn os_tz_offset_secs() -> i64 {
    #[cfg(windows)]
    {
        if let Some(o) = run_hidden(Command::new("powershell").args([
            "-NoProfile", "-Command",
            "[int][System.TimeZoneInfo]::Local.GetUtcOffset([datetime]::UtcNow).TotalSeconds"
        ])) {
            if let Ok(v) = String::from_utf8_lossy(&o.stdout).trim().parse::<i64>() {
                if (-43200..=50400).contains(&v) { return v; }
            }
        }
    }
    19800
}

pub(crate) fn now_epoch() -> i64 {
    SystemTime::now().duration_since(UNIX_EPOCH).map(|d| d.as_secs() as i64).unwrap_or(0)
}

fn civil_from_days(z: i64) -> (i32, u32, u32) {
    let z = z + 719468;
    let era = if z >= 0 { z } else { z - 146096 } / 146097;
    let doe = (z - era * 146097) as u64;
    let yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    let y = yoe as i64 + era * 400;
    let doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    let mp = (5 * doy + 2) / 153;
    let d = (doy - (153 * mp + 2) / 5 + 1) as u32;
    let m = if mp < 10 { mp + 3 } else { mp - 9 } as u32;
    ((y + if m <= 2 { 1 } else { 0 }) as i32, m, d)
}

pub(crate) fn days_from_civil(y: i32, m: u32, d: u32) -> i64 {
    let y = y as i64 - if m <= 2 { 1 } else { 0 };
    let era = if y >= 0 { y } else { y - 399 } / 400;
    let yoe = (y - era * 400) as u64;
    let mp = if m > 2 { m - 3 } else { m + 9 } as u64;
    let doy = (153 * mp + 2) / 5 + d as u64 - 1;
    let doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    era * 146097 + doe as i64 - 719468
}

// (weekday 0=Sun..6, year, month, day, hh, mm, ss) in local tz_off
pub(crate) fn local_parts(epoch: i64, tz_off: i64) -> (usize, i32, u32, u32, u32, u32, u32) {
    let t = epoch + tz_off;
    let days = t.div_euclid(86400);
    let secs = t.rem_euclid(86400) as u32;
    let (y, m, d) = civil_from_days(days);
    let wd = (days + 4).rem_euclid(7) as usize;
    (wd, y, m, d, secs / 3600, (secs % 3600) / 60, secs % 60)
}

fn clock_string(epoch: i64, clock24: bool, tz_off: i64) -> String {
    let (_, _, _, _, hh, mm, _) = local_parts(epoch, tz_off);
    if clock24 {
        format!("{:02}:{:02}", hh, mm)
    } else {
        let ampm = if hh < 12 { "AM" } else { "PM" };
        let h12 = match hh % 12 { 0 => 12, v => v };
        format!("{}:{:02} {}", h12, mm, ampm)
    }
}

// ------------------------------------------------------------------ minimal JSON
#[derive(Clone, Debug)]
pub(crate) enum J {
    Null,
    Bool(bool),
    Num(f64),
    Str(String),
    Arr(Vec<J>),
    Obj(Vec<(String, J)>),
}

impl J {
    pub(crate) fn get(&self, k: &str) -> Option<&J> {
        if let J::Obj(v) = self {
            for (a, b) in v {
                if a == k {
                    return Some(b);
                }
            }
        }
        None
    }
    pub(crate) fn arr(&self) -> Option<&[J]> {
        if let J::Arr(v) = self { Some(v) } else { None }
    }
    pub(crate) fn s(&self) -> Option<&str> {
        if let J::Str(v) = self { Some(v) } else { None }
    }
    pub(crate) fn f(&self) -> Option<f64> {
        match self {
            J::Num(v) => Some(*v),
            J::Str(s) => s.parse::<f64>().ok(),
            _ => None,
        }
    }
    pub(crate) fn i(&self) -> i64 { self.f().map(|v| v.round() as i64).unwrap_or(0) }
    pub(crate) fn truthy(&self) -> bool {
        match self {
            J::Bool(b) => *b,
            J::Num(n) => *n != 0.0,
            J::Str(s) => s == "1" || s.eq_ignore_ascii_case("true"),
            _ => false,
        }
    }
}

struct Parser<'a> { b: &'a [u8], i: usize }

impl<'a> Parser<'a> {
    fn ws(&mut self) {
        while self.i < self.b.len() && matches!(self.b[self.i], b' ' | b'\t' | b'\r' | b'\n') { self.i += 1; }
    }
    fn val(&mut self) -> Option<J> {
        self.ws();
        let c = *self.b.get(self.i)?;
        match c {
            b'{' => {
                self.i += 1;
                let mut o = Vec::new();
                loop {
                    self.ws();
                    if *self.b.get(self.i)? == b'}' { self.i += 1; break; }
                    let k = self.str()?;
                    self.ws();
                    if *self.b.get(self.i)? != b':' { return None; }
                    self.i += 1;
                    let v = self.val()?;
                    o.push((k, v));
                    self.ws();
                    match *self.b.get(self.i)? {
                        b',' => self.i += 1,
                        b'}' => { self.i += 1; break; }
                        _ => return None,
                    }
                }
                Some(J::Obj(o))
            }
            b'[' => {
                self.i += 1;
                let mut a = Vec::new();
                loop {
                    self.ws();
                    if *self.b.get(self.i)? == b']' { self.i += 1; break; }
                    a.push(self.val()?);
                    self.ws();
                    match *self.b.get(self.i)? {
                        b',' => self.i += 1,
                        b']' => { self.i += 1; break; }
                        _ => return None,
                    }
                }
                Some(J::Arr(a))
            }
            b'"' => self.str().map(J::Str),
            b't' => { if self.b[self.i..].starts_with(b"true") { self.i += 4; Some(J::Bool(true)) } else { None } }
            b'f' => { if self.b[self.i..].starts_with(b"false") { self.i += 5; Some(J::Bool(false)) } else { None } }
            b'n' => { if self.b[self.i..].starts_with(b"null") { self.i += 4; Some(J::Null) } else { None } }
            _ => {
                let st = self.i;
                while self.i < self.b.len() && matches!(self.b[self.i], b'-' | b'+' | b'.' | b'e' | b'E' | b'0'..=b'9') { self.i += 1; }
                let s = std::str::from_utf8(&self.b[st..self.i]).ok()?;
                s.parse::<f64>().ok().map(J::Num)
            }
        }
    }
    fn str(&mut self) -> Option<String> {
        self.ws();
        if *self.b.get(self.i)? != b'"' { return None; }
        self.i += 1;
        let mut out = String::new();
        loop {
            let c = *self.b.get(self.i)?;
            self.i += 1;
            match c {
                b'"' => break,
                b'\\' => {
                    let e = *self.b.get(self.i)?;
                    self.i += 1;
                    match e {
                        b'"' => out.push('"'), b'\\' => out.push('\\'), b'/' => out.push('/'),
                        b'n' => out.push('\n'), b't' => out.push('\t'), b'r' => out.push('\r'),
                        b'b' => out.push('\u{8}'), b'f' => out.push('\u{c}'),
                        b'u' => {
                            let h = std::str::from_utf8(self.b.get(self.i..self.i + 4)?).ok()?;
                            self.i += 4;
                            let cp = u32::from_str_radix(h, 16).ok()?;
                            out.push(char::from_u32(cp).unwrap_or('?'));
                        }
                        _ => out.push('?'),
                    }
                }
                _ => {
                    let start = self.i - 1;
                    while self.i < self.b.len() && (self.b[self.i] & 0xC0) == 0x80 { self.i += 1; }
                    out.push_str(std::str::from_utf8(&self.b[start..self.i]).unwrap_or("?"));
                }
            }
        }
        Some(out)
    }
}

pub(crate) fn parse_json(s: &str) -> Option<J> {
    let mut p = Parser { b: s.as_bytes(), i: 0 };
    p.val()
}

// ------------------------------------------------------------------ config + cache
#[derive(Clone)]
struct Config {
    auto_location: bool,
    lat: f64,
    lon: f64,
    place: String,
    tz: String,
    tz_offset_secs: i64,
    units: String,
    clock24: bool,
    forecast_days: i64,
    bind: String,
    port: u16,
    ui_bind: String,
    ui_port: u16,
    token: String,
    stocks: Vec<(String, String)>,
    universe: Vec<String>,
    orientation: String,
    ics: Vec<String>,
    cpu_name: String,
    cpu_cores: i32,
    cpu_threads: i32,
    lhm: bool,
    weather_refresh: u64,
    stocks_refresh: u64,
    cal_refresh: u64,
    media: bool,
    ms_client_id: String,
    ms_tenant: String,
    teams_enabled: bool,
}

fn home_dir() -> PathBuf {
    env::var_os("USERPROFILE").or_else(|| env::var_os("HOME")).map(PathBuf::from).unwrap_or_else(|| PathBuf::from("."))
}

fn config_dir() -> PathBuf { home_dir().join(".config").join("kt3hub") }
fn conf_path() -> PathBuf { config_dir().join("hub.conf") }
pub(crate) fn cache_dir() -> PathBuf { config_dir().join("cache") }

fn cache_write(name: &str, data: &str) {
    let p = cache_dir().join(name);
    let _ = fs::create_dir_all(cache_dir());
    let _ = fs::write(p, data);
}
fn cache_read(name: &str) -> Option<String> {
    fs::read_to_string(cache_dir().join(name)).ok().filter(|s| !s.trim().is_empty())
}

const PIN_BYTES: usize = 60 * 300;

#[derive(Clone, Default)]
struct PinState { rev: i64, img: bool, note: String, art: Vec<u8> }
static PIN_STATE: OnceLock<Mutex<PinState>> = OnceLock::new();

fn pin_save(p: &PinState) {
    cache_write("pin.tsv", &format!("rev\t{}\nmode\t{}\ntext\t{}\n", p.rev, if p.img { "img" } else { "text" }, p.note.replace(['\t', '\r', '\n'], " ")));
    let ap = cache_dir().join("pin_art.bin");
    if p.img && p.art.len() == PIN_BYTES { let _ = fs::write(&ap, &p.art); } else { let _ = fs::remove_file(&ap); }
}
fn pin_load(p: &mut PinState) {
    if let Some(c) = cache_read("pin.tsv") {
        for line in c.lines() {
            let f: Vec<&str> = line.split('\t').collect();
            if f.len() < 2 { continue; }
            match f[0] {
                "rev" => p.rev = f[1].parse().unwrap_or(0),
                "mode" => p.img = f[1] == "img",
                "text" => p.note = f[1].to_string(),
                _ => {}
            }
        }
    }
    if p.img {
        if let Ok(b) = fs::read(cache_dir().join("pin_art.bin")) {
            if b.len() == PIN_BYTES { p.art = b; } else { p.img = false; p.art.clear(); }
        } else { p.img = false; }
    }
}
fn pin_state() -> &'static Mutex<PinState> {
    PIN_STATE.get_or_init(|| { let mut p = PinState::default(); pin_load(&mut p); Mutex::new(p) })
}
fn pin_set_text(text: &str) {
    let mut p = pin_state().lock().unwrap();
    p.rev += 1; p.img = false; p.note = text.replace(['\t', '\r', '\n'], " ").trim().chars().take(270).collect(); p.art.clear();
    pin_save(&p);
}
fn pin_set_img(art: Vec<u8>, note: &str) {
    if art.len() != PIN_BYTES { return; }
    let mut p = pin_state().lock().unwrap();
    p.rev += 1; p.img = true; p.note = note.to_string(); p.art = art;
    pin_save(&p);
}
fn pin_tsv() -> String {
    let p = pin_state().lock().unwrap();
    format!("rev\t{}\nmode\t{}\ntext\t{}\n", p.rev, if p.img { "img" } else { "text" }, p.note)
}
fn pin_art() -> Vec<u8> {
    let p = pin_state().lock().unwrap();
    if p.img { p.art.clone() } else { Vec::new() }
}
fn pin_from_clipboard(bridge: &WinBridge) -> bool {
    let (img, text) = { let lv = bridge.live.lock().unwrap(); (lv.clip_img.clone(), lv.clips.first().cloned().unwrap_or_default()) };
    if img.len() == PIN_BYTES { pin_set_img(img, "Clipboard screenshot"); return true; }
    if !text.is_empty() { pin_set_text(&text); return true; }
    false
}

fn default_stocks() -> Vec<(String, String)> {
    vec![
        ("^NSEI".into(), "NIFTY 50".into()),
        ("^BSESN".into(), "SENSEX".into()),
        ("^NSEBANK".into(), "BANK NIFTY".into()),
        ("^INDIAVIX".into(), "INDIA VIX".into()),
        ("RELIANCE.NS".into(), "RELIANCE".into()),
        ("TCS.NS".into(), "TCS".into()),
        ("HDFCBANK.NS".into(), "HDFCBANK".into()),
        ("INFY.NS".into(), "INFY".into()),
        ("ITC.NS".into(), "ITC".into()),
        ("LT.NS".into(), "LT".into()),
    ]
}

fn default_universe() -> Vec<String> {
    ["RELIANCE.NS","TCS.NS","HDFCBANK.NS","INFY.NS","ITC.NS","LT.NS","SBIN.NS","BHARTIARTL.NS","ICICIBANK.NS","KOTAKBANK.NS","AXISBANK.NS","HINDUNILVR.NS","MARUTI.NS","SUNPHARMA.NS","TITAN.NS","TATASTEEL.NS","WIPRO.NS","ASIANPAINT.NS","BAJFINANCE.NS","ADANIENT.NS"]
        .iter().map(|s| s.to_string()).collect()
}

fn default_config() -> Config {
    Config {
        auto_location: true,
        lat: 0.0,
        lon: 0.0,
        place: String::new(),
        tz: "auto".into(),
        tz_offset_secs: os_tz_offset_secs(),
        units: "metric".into(),
        clock24: true,
        forecast_days: 4,
        bind: "0.0.0.0".into(),
        port: 8765,
        ui_bind: "127.0.0.1".into(),
        ui_port: 8766,
        token: String::new(),
        stocks: default_stocks(),
        universe: default_universe(),
        orientation: "landscape".into(),
        ics: Vec::new(),
        cpu_name: String::new(),
        cpu_cores: 0,
        cpu_threads: 0,
        lhm: false,
        weather_refresh: 60,
        stocks_refresh: 30,
        cal_refresh: 300,
        media: true,
        ms_client_id: String::new(),
        ms_tenant: "common".into(),
        teams_enabled: true,
    }
}

fn normalize_config(c: &mut Config) {
    c.stocks.truncate(MAX_STOCKS);
    c.universe.truncate(30);
    if c.orientation != "portrait" { c.orientation = "landscape".into(); }
    if c.forecast_days < 1 { c.forecast_days = 1; }
    if c.forecast_days > 5 { c.forecast_days = 5; }
    if c.weather_refresh < 10 { c.weather_refresh = 10; }
    if c.weather_refresh > 3600 { c.weather_refresh = 3600; }
    if c.stocks_refresh < 10 { c.stocks_refresh = 10; }
    if c.stocks_refresh > 600 { c.stocks_refresh = 600; }
    if c.cal_refresh < 30 { c.cal_refresh = 30; }
    if c.cal_refresh > 7200 { c.cal_refresh = 7200; }
    if !c.units.starts_with("imp") { c.units = "metric".into(); } else { c.units = "imperial".into(); }
}

fn load_config() -> Config {
    let mut c = default_config();
    if let Ok(text) = fs::read_to_string(conf_path()) {
        for line in text.lines() {
            let l = line.trim();
            if l.is_empty() || l.starts_with('#') { continue; }
            let Some((k, v)) = l.split_once('=') else { continue };
            let k = k.trim();
            let v = v.trim();
            match k {
                "auto_location" => c.auto_location = v == "1" || v.eq_ignore_ascii_case("true"),
                "lat" => c.lat = v.parse().unwrap_or(c.lat),
                "lon" => c.lon = v.parse().unwrap_or(c.lon),
                "place" => c.place = v.into(),
                "tz" => c.tz = v.into(),
                "tz_offset_secs" => c.tz_offset_secs = v.parse().unwrap_or(c.tz_offset_secs),
                "units" => c.units = v.into(),
                "clock24" => c.clock24 = v == "1" || v.eq_ignore_ascii_case("true"),
                "forecast_days" => c.forecast_days = v.parse().unwrap_or(c.forecast_days),
                "bind" => c.bind = v.into(),
                "port" => c.port = v.parse().unwrap_or(c.port),
                "ui_bind" => c.ui_bind = v.into(),
                "ui_port" => c.ui_port = v.parse().unwrap_or(c.ui_port),
                "token" => c.token = v.into(),
                "stocks" => {
                    c.stocks.clear();
                    for part in v.split(',') {
                        let p = part.trim();
                        if p.is_empty() { continue; }
                        if let Some((sym, label)) = p.split_once(':') {
                            c.stocks.push((sym.trim().into(), label.trim().into()));
                        } else {
                            c.stocks.push((p.into(), p.into()));
                        }
                    }
                }
                "universe" => {
                    c.universe = v.split(',').map(|x| x.trim().to_string()).filter(|x| !x.is_empty()).collect();
                }
                "orientation" => c.orientation = v.into(),
                "ics" => c.ics.push(v.into()),
                "cpu_name" => c.cpu_name = v.into(),
                "cpu_cores" => c.cpu_cores = v.parse().unwrap_or(c.cpu_cores),
                "cpu_threads" => c.cpu_threads = v.parse().unwrap_or(c.cpu_threads),
                "lhm" => c.lhm = v == "1" || v.eq_ignore_ascii_case("true"),
                "weather_refresh" => c.weather_refresh = v.parse().unwrap_or(c.weather_refresh),
                "stocks_refresh" => c.stocks_refresh = v.parse().unwrap_or(c.stocks_refresh),
                "cal_refresh" => c.cal_refresh = v.parse().unwrap_or(c.cal_refresh),
                "media" => c.media = v == "1" || v.eq_ignore_ascii_case("true"),
                "ms_client_id" => c.ms_client_id = v.into(),
                "ms_tenant" => c.ms_tenant = v.into(),
                "teams_enabled" => c.teams_enabled = v == "1" || v.eq_ignore_ascii_case("true"),
                _ => {}
            }
        }
    }
    if c.token.is_empty() {
        if let Ok(t) = env::var("KT3_TOKEN") { c.token = t; }
    }
    if c.token.is_empty() {
        if let Ok(t) = fs::read_to_string(home_dir().join(".config").join("inkwell").join("dashboard-token")) {
            c.token = t.trim().into();
        }
    }
    if c.token.is_empty() {
        let tokfile = config_dir().join("token");
        if let Ok(t) = fs::read_to_string(&tokfile) {
            c.token = t.trim().into();
        } else {
            let nanos = SystemTime::now().duration_since(UNIX_EPOCH).map(|d| d.as_nanos()).unwrap_or(0);
            let mut x = (nanos ^ ((std::process::id() as u128) << 32) ^ 0x9E3779B97F4A7C15u128) as u64;
            let mut tok = String::new();
            for _ in 0..24 {
                x ^= x << 13; x ^= x >> 7; x ^= x << 17;
                tok.push(char::from_digit((x % 16) as u32, 16).unwrap());
            }
            let _ = fs::create_dir_all(config_dir());
            let _ = fs::write(&tokfile, &tok);
            c.token = tok;
        }
    }
    normalize_config(&mut c);
    c.tz_offset_secs = os_tz_offset_secs();
    if !conf_path().exists() { save_config(&c); }
    c
}

fn windows_geolocate() -> Option<(f64, f64)> {
    #[cfg(windows)]
    {
        let script = r#"
Add-Type -AssemblyName System.Runtime.WindowsRuntime
$op = [Windows.Devices.Geolocation.Geolocator,Windows.Devices.Geolocation,ContentType=WindowsRuntime]::new().GetGeopositionAsync()
$t0 = Get-Date
while ($op.Status -eq 0 -and ((Get-Date) - $t0).TotalSeconds -lt 4) { Start-Sleep -Milliseconds 120 }
if ($op.Status -eq 1) {
  $p = $op.GetResults().Coordinate.Point.Position
  Write-Output ("{0}`t{1}" -f $p.Latitude, $p.Longitude)
}
"#;
        if let Some(o) = run_hidden(Command::new("powershell").args(["-NoProfile", "-NonInteractive", "-Command", script])) {
            let txt = String::from_utf8_lossy(&o.stdout);
            let f: Vec<&str> = txt.trim().split('\t').collect();
            if f.len() >= 2 {
                if let (Ok(la), Ok(lo)) = (f[0].trim().parse::<f64>(), f[1].trim().parse::<f64>()) {
                    if la.abs() > 0.001 || lo.abs() > 0.001 { return Some((la, lo)); }
                }
            }
        }
    }
    None
}

fn reverse_place(lat: f64, lon: f64) -> Option<String> {
    let url = format!("https://nominatim.openstreetmap.org/reverse?format=jsonv2&lat={:.5}&lon={:.5}&zoom=14", lat, lon);
    let txt = curl(&url, 5)?;
    let j = parse_json(&txt)?;
    let a = j.get("address")?;
    let sub = a.get("suburb").or_else(|| a.get("neighbourhood")).or_else(|| a.get("town")).or_else(|| a.get("village")).or_else(|| a.get("city_district")).and_then(|v| v.s()).unwrap_or("");
    let city = a.get("city").or_else(|| a.get("state_district")).or_else(|| a.get("county")).or_else(|| a.get("state")).and_then(|v| v.s()).unwrap_or("");
    if !sub.is_empty() && !city.is_empty() && !sub.eq_ignore_ascii_case(city) {
        Some(format!("{}, {}", sub, city))
    } else if !city.is_empty() {
        Some(city.to_string())
    } else if !sub.is_empty() {
        Some(sub.to_string())
    } else { None }
}

fn detect_location(c: &mut Config) -> bool {
    let os_off = os_tz_offset_secs();
    c.tz_offset_secs = os_off;
    if let Some((la, lo)) = windows_geolocate() {
        c.lat = la; c.lon = lo;
        if let Some(pl) = reverse_place(la, lo) { c.place = pl; }
        c.tz = "auto".into();
        eprintln!("location: Windows Geolocation -> {:.4}, {:.4} ({})", c.lat, c.lon, c.place);
        return true;
    }
    if let Some(txt) = curl("https://ipwho.is/", 5) {
        if let Some(j) = parse_json(&txt) {
            if j.get("success").map(|v| v.truthy()).unwrap_or(false) {
                if let (Some(la), Some(lo)) = (j.get("latitude").and_then(|v| v.f()), j.get("longitude").and_then(|v| v.f())) {
                    c.lat = la; c.lon = lo;
                    let city = j.get("city").and_then(|v| v.s()).unwrap_or("");
                    let reg = j.get("region").and_then(|v| v.s()).unwrap_or("");
                    if !city.is_empty() && !reg.is_empty() && !city.eq_ignore_ascii_case(reg) {
                        c.place = format!("{}, {}", city, reg);
                    } else if !city.is_empty() {
                        c.place = city.to_string();
                    }
                    if let Some(tz) = j.get("timezone") {
                        if let Some(id) = tz.get("id").and_then(|v| v.s()) { c.tz = id.to_string(); }
                        if let Some(off) = tz.get("offset").map(|v| v.i()) { if off != 0 { c.tz_offset_secs = off; } }
                    }
                    eprintln!("location: IP geolocation (ipwho.is) -> {:.4}, {:.4} ({})", c.lat, c.lon, c.place);
                    return true;
                }
            }
        }
    }
    if let Some(txt) = curl("https://ipapi.co/json/", 5) {
        if let Some(j) = parse_json(&txt) {
            if let (Some(la), Some(lo)) = (j.get("latitude").and_then(|v| v.f()), j.get("longitude").and_then(|v| v.f())) {
                c.lat = la; c.lon = lo;
                let city = j.get("city").and_then(|v| v.s()).unwrap_or("");
                let reg = j.get("region").and_then(|v| v.s()).unwrap_or("");
                if !city.is_empty() && !reg.is_empty() && !city.eq_ignore_ascii_case(reg) {
                    c.place = format!("{}, {}", city, reg);
                } else if !city.is_empty() {
                    c.place = city.to_string();
                }
                if let Some(id) = j.get("timezone").and_then(|v| v.s()) { c.tz = id.to_string(); }
                eprintln!("location: IP geolocation (ipapi.co) -> {:.4}, {:.4} ({})", c.lat, c.lon, c.place);
                return true;
            }
        }
    }
    false
}

fn save_config(c: &Config) {
    let _ = fs::create_dir_all(config_dir());
    let stocks: Vec<String> = c.stocks.iter().map(|(s, l)| format!("{}:{}", s, l)).collect();
    let mut out = String::new();
    out.push_str("# kt3hub config - editable from the companion UI (http://127.0.0.1:8766/)\n");
    out.push_str(&format!("auto_location = {}\nlat = {}\nlon = {}\nplace = {}\ntz = {}\ntz_offset_secs = {}\n",
        if c.auto_location { 1 } else { 0 }, c.lat, c.lon, c.place, c.tz, c.tz_offset_secs));
    out.push_str(&format!("units = {}\nclock24 = {}\nforecast_days = {}\n", c.units, if c.clock24 { 1 } else { 0 }, c.forecast_days));
    out.push_str(&format!("bind = {}\nport = {}\nui_bind = {}\nui_port = {}\n", c.bind, c.port, c.ui_bind, c.ui_port));
    out.push_str(&format!("token = {}\n", c.token));
    out.push_str(&format!("stocks = {}\n", stocks.join(",")));
    out.push_str(&format!("universe = {}\n", c.universe.join(",")));
    out.push_str(&format!("orientation = {}\n", c.orientation));
    for u in &c.ics { out.push_str(&format!("ics = {}\n", u)); }
    out.push_str(&format!("cpu_name = {}\ncpu_cores = {}\ncpu_threads = {}\nlhm = {}\n", c.cpu_name, c.cpu_cores, c.cpu_threads, if c.lhm { 1 } else { 0 }));
    out.push_str(&format!("weather_refresh = {}\nstocks_refresh = {}\ncal_refresh = {}\n", c.weather_refresh, c.stocks_refresh, c.cal_refresh));
    out.push_str(&format!("media = {}\nms_client_id = {}\nms_tenant = {}\nteams_enabled = {}\n",
        if c.media { 1 } else { 0 }, c.ms_client_id, c.ms_tenant, if c.teams_enabled { 1 } else { 0 }));
    let _ = fs::write(conf_path(), out);
}

// ------------------------------------------------------------------ state
#[derive(Clone, Default)]
struct Stock { name: String, sym: String, value: f64, chg: f64, pct: f64, spark: Vec<i32> }
#[derive(Clone, Default)]
struct Day { label: String, cond: String, lo: i32, hi: i32, rain: i32 }
#[derive(Clone, Default)]
struct HourFc { label: String, cond: String, temp: i32, rain: i32 }
#[derive(Clone, Default)]
struct Cal { time: String, title: String }
#[derive(Clone, Default)]
struct Pc {
    gpu_name: String, gpu_temp: i32, gpu_load: i32, gpu_mem_used: f64, gpu_mem_total: f64,
    gpu_power: i32, gpu_clock: i32, gpu_fan: i32,
    cpu_name: String, cpu_cores: i32, cpu_threads: i32, cpu_load: i32, cpu_temp: i32,
    ram_spec: String, ram_used: f64, ram_total: f64, ram_pct: i32,
    pc_model: String, battery: i32, ac: i32, disk_pct: i32, disk_used_gb: f64, disk_total_gb: f64,
    uptime: String, fps: i32, fps_low: i32, latency: f64, frame_ms: f64,
    net_rx_mbps: f64, net_tx_mbps: f64, top_proc: String, wifi_ssid: String, wifi_mbps: i32,
}
#[derive(Clone, Default)]
struct State {
    has_weather: bool, temp: i32, feels: i32, hum: i32, wind: i32, is_day: i32,
    cond: String, desc: String, sunrise: String, sunset: String, days: Vec<Day>, hours: Vec<HourFc>,
    uv_idx: i32, wind_dir: String, wind_gust: i32,
    has_air: bool, pm25: i32, air_desc: String, idx: Vec<Stock>, stk: Vec<Stock>, win: Vec<Stock>, lose: Vec<Stock>,
    mkt_state: String, cal: Vec<Cal>, pc: Pc, updated: i64, tz_offset_secs: i64,
    job_banner: String, job_done_until: i64,
}

// ------------------------------------------------------------------ fetch helpers
#[cfg(windows)]
use std::os::windows::process::CommandExt;

pub(crate) fn run_hidden(cmd: &mut Command) -> Option<std::process::Output> {
    #[cfg(windows)]
    { cmd.creation_flags(0x08000000); }
    cmd.output().ok()
}

/// Transport fallback: curl.exe first, then PowerShell Invoke-WebRequest.
pub(crate) fn curl(url: &str, timeout_s: u64) -> Option<String> {
    if let Some(o) = run_hidden(Command::new(CURL).args(["-sS", "-L", "--max-time", &timeout_s.to_string(), "-A", "kt3hub/2.0", url])) {
        if o.status.success() {
            let s = String::from_utf8_lossy(&o.stdout).to_string();
            if !s.trim().is_empty() { return Some(s); }
        }
    }
    #[cfg(windows)]
    {
        let safe = url.replace('\'', "''");
        let script = format!("[Console]::OutputEncoding=[System.Text.Encoding]::UTF8; (Invoke-WebRequest -UseBasicParsing -TimeoutSec {} -Uri '{}').Content", timeout_s, safe);
        if let Some(o) = run_hidden(Command::new("powershell").args(["-NoProfile", "-Command", &script])) {
            if o.status.success() {
                let s = String::from_utf8_lossy(&o.stdout).to_string();
                if !s.trim().is_empty() { return Some(s); }
            }
        }
    }
    eprintln!("fetch failed: {}", &url[..url.len().min(90)]);
    None
}

pub(crate) fn urlenc(s: &str) -> String {
    let mut o = String::new();
    for b in s.bytes() {
        if b.is_ascii_alphanumeric() || matches!(b, b'-' | b'_' | b'.' | b'~') { o.push(b as char); }
        else { o.push_str(&format!("%{:02X}", b)); }
    }
    o
}

fn urldecode(s: &str) -> String {
    let b = s.as_bytes();
    let mut out: Vec<u8> = Vec::new();
    let mut i = 0;
    while i < b.len() {
        match b[i] {
            b'%' if i + 2 < b.len() => {
                if let Ok(v) = u8::from_str_radix(&s[i + 1..i + 3], 16) { out.push(v); i += 3; } else { out.push(b[i]); i += 1; }
            }
            b'+' => { out.push(b' '); i += 1; }
            c => { out.push(c); i += 1; }
        }
    }
    String::from_utf8_lossy(&out).to_string()
}

fn wmo(code: i64) -> (&'static str, &'static str) {
    match code {
        0 => ("clear", "Clear sky"), 1 => ("partly", "Mainly clear"), 2 => ("partly", "Partly cloudy"),
        3 => ("overcast", "Overcast"), 45 | 48 => ("fog", "Fog"), 51..=57 => ("drizzle", "Drizzle"),
        61..=67 => ("rain", "Rain"), 71..=77 | 85 | 86 => ("snow", "Snow"), 80..=82 => ("showers", "Showers"),
        95..=99 => ("thunder", "Thunderstorm"), _ => ("cloudy", "Cloudy"),
    }
}

fn wwo(code: i64) -> (&'static str, &'static str) {
    match code {
        113 => ("clear", "Clear sky"), 116 => ("partly", "Partly cloudy"), 119 | 122 => ("overcast", "Overcast"),
        143 | 248 | 260 => ("fog", "Fog"), 176 | 263 | 266 | 293 | 296 | 299 | 302 | 305 | 308 => ("rain", "Rain"),
        353 | 356 | 359 => ("showers", "Showers"), 200 | 386 | 389 | 392 | 395 => ("thunder", "Thunderstorm"),
        179 | 182 | 185 | 227 | 230 | 317 | 320 | 323 | 326 | 329 | 332 | 335 | 338 | 362 | 365 | 368 | 371 | 374 | 377 => ("snow", "Snow"),
        _ => ("cloudy", "Cloudy"),
    }
}

fn aqi_label(pm: f64) -> &'static str {
    if pm <= 30.0 { "Good" } else if pm <= 60.0 { "Moderate" } else if pm <= 90.0 { "Poor" } else if pm <= 120.0 { "Unhealthy" } else { "Hazardous" }
}

fn downsample(vals: &[f64], n: usize) -> Vec<i32> {
    if vals.is_empty() { return Vec::new(); }
    let lo = vals.iter().cloned().fold(f64::INFINITY, f64::min);
    let hi = vals.iter().cloned().fold(f64::NEG_INFINITY, f64::max);
    let rng = if hi > lo { hi - lo } else { 1.0 };
    let m = vals.len();
    (0..n.min(m)).map(|i| {
        let idx = if n <= 1 { 0 } else { i * (m - 1) / (n - 1) };
        (((vals[idx] - lo) / rng) * 100.0).round() as i32
    }).collect()
}

// ------------------------------------------------------------------ weather
fn compass_dir(deg: f64) -> &'static str {
    const DIRS: [&str; 8] = ["N", "NE", "E", "SE", "S", "SW", "W", "NW"];
    let idx = (((deg % 360.0) + 360.0) % 360.0 / 45.0).round() as usize % 8;
    DIRS[idx]
}

fn weather_cache_lines(st: &State) -> String {
    let mut o = String::new();
    if st.has_weather {
        o.push_str(&format!("weather\t{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}\n", st.temp, st.feels, st.hum, st.wind, st.is_day, st.cond, st.desc, st.sunrise, st.sunset));
        o.push_str(&format!("wxtra\t{}\t{}\t{}\n", st.uv_idx, st.wind_dir, st.wind_gust));
        for d in &st.days { o.push_str(&format!("day\t{}\t{}\t{}\t{}\t{}\n", d.label, d.cond, d.lo, d.hi, d.rain)); }
        for h in &st.hours { o.push_str(&format!("hour\t{}\t{}\t{}\t{}\n", h.label, h.cond, h.temp, h.rain)); }
    }
    if st.has_air { o.push_str(&format!("air\t{}\t{}\n", st.pm25, st.air_desc)); }
    o
}

fn apply_weather_cache(text: &str, st: &mut State) {
    let mut days = Vec::new();
    let mut hours = Vec::new();
    for line in text.lines() {
        let f: Vec<&str> = line.split('\t').collect();
        match f.first().copied() {
            Some("weather") if f.len() >= 10 => {
                st.temp = f[1].parse().unwrap_or(0); st.feels = f[2].parse().unwrap_or(0);
                st.hum = f[3].parse().unwrap_or(0); st.wind = f[4].parse().unwrap_or(0);
                st.is_day = f[5].parse().unwrap_or(1); st.cond = f[6].into(); st.desc = f[7].into();
                st.sunrise = f[8].into(); st.sunset = f[9].into(); st.has_weather = true;
            }
            Some("wxtra") if f.len() >= 4 => {
                st.uv_idx = f[1].parse().unwrap_or(0);
                st.wind_dir = f[2].into();
                st.wind_gust = f[3].parse().unwrap_or(0);
            }
            Some("day") if f.len() >= 6 => days.push(Day { label: f[1].into(), cond: f[2].into(), lo: f[3].parse().unwrap_or(0), hi: f[4].parse().unwrap_or(0), rain: f[5].parse().unwrap_or(0) }),
            Some("hour") if f.len() >= 5 => hours.push(HourFc { label: f[1].into(), cond: f[2].into(), temp: f[3].parse().unwrap_or(0), rain: f[4].parse().unwrap_or(0) }),
            Some("air") if f.len() >= 3 => { st.pm25 = f[1].parse().unwrap_or(0); st.air_desc = f[2].into(); st.has_air = true; }
            _ => {}
        }
    }
    if !days.is_empty() { st.days = days; }
    if !hours.is_empty() { st.hours = hours; }
}

fn apply_openmeteo(cfg: &Config, j: &J, st: &mut State) -> bool {
    let Some(cur) = j.get("current") else { return false };
    if let Some(off) = j.get("utc_offset_seconds").map(|v| v.i()) {
        if (-43200..=50400).contains(&off) && off != 0 { st.tz_offset_secs = off; }
    }
    st.temp = cur.get("temperature_2m").and_then(|v| v.f()).unwrap_or(0.0).round() as i32;
    st.feels = cur.get("apparent_temperature").and_then(|v| v.f()).unwrap_or(0.0).round() as i32;
    st.hum = cur.get("relative_humidity_2m").map(|v| v.i()).unwrap_or(0) as i32;
    st.wind = cur.get("wind_speed_10m").and_then(|v| v.f()).unwrap_or(0.0).round() as i32;
    st.uv_idx = cur.get("uv_index").and_then(|v| v.f()).unwrap_or(0.0).round() as i32;
    st.wind_gust = cur.get("wind_gusts_10m").and_then(|v| v.f()).unwrap_or(0.0).round() as i32;
    st.wind_dir = cur.get("wind_direction_10m").and_then(|v| v.f()).map(compass_dir).unwrap_or("").into();
    st.is_day = cur.get("is_day").map(|v| v.i()).unwrap_or(1) as i32;
    let (cond, desc) = wmo(cur.get("weather_code").map(|v| v.i()).unwrap_or(0));
    st.cond = cond.into(); st.desc = desc.into(); st.has_weather = true;
    if let Some(d) = j.get("daily") {
        let times = d.get("time").and_then(|v| v.arr()).unwrap_or(&[]);
        let codes = d.get("weather_code").and_then(|v| v.arr()).unwrap_or(&[]);
        let his = d.get("temperature_2m_max").and_then(|v| v.arr()).unwrap_or(&[]);
        let los = d.get("temperature_2m_min").and_then(|v| v.arr()).unwrap_or(&[]);
        let rains = d.get("precipitation_probability_max").and_then(|v| v.arr()).unwrap_or(&[]);
        let mut days = Vec::new();
        let n = (cfg.forecast_days as usize).min(4);
        for i in 1..times.len().min(n + 1) {
            let ds = times[i].s().unwrap_or("");
            let mut it = ds.split('-');
            let (y, m, dd) = (
                it.next().and_then(|v| v.parse::<i32>().ok()).unwrap_or(2026),
                it.next().and_then(|v| v.parse::<u32>().ok()).unwrap_or(1),
                it.next().and_then(|v| v.parse::<u32>().ok()).unwrap_or(1),
            );
            let wd = (days_from_civil(y, m, dd) + 4).rem_euclid(7) as usize;
            let c = codes.get(i).map(|v| v.i()).unwrap_or(0);
            days.push(Day {
                label: DAYS[wd].into(), cond: wmo(c).0.into(),
                lo: los.get(i).and_then(|v| v.f()).unwrap_or(0.0).round() as i32,
                hi: his.get(i).and_then(|v| v.f()).unwrap_or(0.0).round() as i32,
                rain: rains.get(i).and_then(|v| v.f()).unwrap_or(0.0).round() as i32,
            });
        }
        if !days.is_empty() { st.days = days; }
        let sr = d.get("sunrise").and_then(|v| v.arr()).and_then(|a| a.first()).and_then(|v| v.s()).unwrap_or("");
        let ss = d.get("sunset").and_then(|v| v.arr()).and_then(|a| a.first()).and_then(|v| v.s()).unwrap_or("");
        st.sunrise = sr.get(11..16).unwrap_or("--:--").into();
        st.sunset = ss.get(11..16).unwrap_or("--:--").into();
    }
    if let Some(h) = j.get("hourly") {
        let times = h.get("time").and_then(|v| v.arr()).unwrap_or(&[]);
        let codes = h.get("weather_code").and_then(|v| v.arr()).unwrap_or(&[]);
        let temps = h.get("temperature_2m").and_then(|v| v.arr()).unwrap_or(&[]);
        let rains = h.get("precipitation_probability").and_then(|v| v.arr()).unwrap_or(&[]);
        let mut hours = Vec::new();
        for i in 1..times.len().min(7) {
            let ts = times[i].s().unwrap_or("");
            let lbl = ts.get(11..13).map(|hh| format!("{}h", hh)).unwrap_or_else(|| format!("+{}h", i));
            let c = codes.get(i).map(|v| v.i()).unwrap_or(0);
            hours.push(HourFc {
                label: lbl,
                cond: wmo(c).0.into(),
                temp: temps.get(i).and_then(|v| v.f()).unwrap_or(0.0).round() as i32,
                rain: rains.get(i).and_then(|v| v.f()).unwrap_or(0.0).round() as i32,
            });
        }
        if !hours.is_empty() { st.hours = hours; }
    }
    true
}

/// Fallback weather source: wttr.in JSON.
fn apply_wttr(cfg: &Config, j: &J, st: &mut State) -> bool {
    let Some(cur) = j.get("current_condition").and_then(|v| v.arr()).and_then(|a| a.first()) else { return false };
    let imperial = cfg.units.starts_with("imp");
    let tv = cur.get(if imperial { "temp_F" } else { "temp_C" }).and_then(|v| v.f()).unwrap_or(0.0);
    let fv = cur.get(if imperial { "FeelsLikeF" } else { "FeelsLikeC" }).and_then(|v| v.f()).unwrap_or(tv);
    st.temp = tv.round() as i32; st.feels = fv.round() as i32;
    st.hum = cur.get("humidity").map(|v| v.i()).unwrap_or(0) as i32;
    st.wind = cur.get(if imperial { "windspeedMiles" } else { "windspeedKmph" }).map(|v| v.i()).unwrap_or(0) as i32;
    let (wd, _, _, _, hh, _, _) = local_parts(now_epoch(), cfg.tz_offset_secs);
    st.is_day = if (6..18).contains(&hh) { 1 } else { 0 };
    let code = cur.get("weatherCode").map(|v| v.i()).unwrap_or(0);
    let (cond, desc) = wwo(code);
    st.cond = cond.into(); st.desc = desc.into();
    let _ = wd;
    if let Some(arr) = j.get("weather").and_then(|v| v.arr()) {
        let mut days = Vec::new();
        let n = (cfg.forecast_days as usize).min(4);
        for (i, d) in arr.iter().enumerate() {
            if i >= n { break; }
            let ds = d.get("date").and_then(|v| v.s()).unwrap_or("");
            let mut it = ds.split('-');
            let (y, m, dd) = (
                it.next().and_then(|v| v.parse::<i32>().ok()).unwrap_or(2026),
                it.next().and_then(|v| v.parse::<u32>().ok()).unwrap_or(1),
                it.next().and_then(|v| v.parse::<u32>().ok()).unwrap_or(1),
            );
            let wd = (days_from_civil(y, m, dd) + 4).rem_euclid(7) as usize;
            let hi = d.get(if imperial { "maxtempF" } else { "maxtempC" }).and_then(|v| v.f()).unwrap_or(0.0).round() as i32;
            let lo = d.get(if imperial { "mintempF" } else { "mintempC" }).and_then(|v| v.f()).unwrap_or(0.0).round() as i32;
            let mut rain = 0i64;
            if let Some(hs) = d.get("hourly").and_then(|v| v.arr()) {
                for h in hs { let r = h.get("chanceofrain").map(|v| v.i()).unwrap_or(0); if r > rain { rain = r; } }
            }
            let code = d.get("hourly").and_then(|v| v.arr()).and_then(|a| a.get(4)).and_then(|h| h.get("weatherCode")).map(|v| v.i()).unwrap_or(113);
            days.push(Day { label: DAYS[wd].into(), cond: wwo(code).0.into(), lo, hi, rain: rain as i32 });
        }
        if !days.is_empty() { st.days = days; }
        if let Some(a) = d0_astro(arr) { st.sunrise = a.0; st.sunset = a.1; }
    }
    st.has_weather = true;
    true
}

fn d0_astro(arr: &[J]) -> Option<(String, String)> {
    let a = arr.first()?.get("astronomy")?.arr()?.first()?;
    let sr = a.get("sunrise").and_then(|v| v.s()).unwrap_or("--:--");
    let ss = a.get("sunset").and_then(|v| v.s()).unwrap_or("--:--");
    Some((sr.into(), ss.into()))
}

fn fetch_weather(cfg: &Config, st: &mut State) {
    let imperial = cfg.units.starts_with("imp");
    let tu = if imperial { "&temperature_unit=fahrenheit&wind_speed_unit=mph" } else { "" };
    let url = format!(
        "https://api.open-meteo.com/v1/forecast?latitude={}&longitude={}&timezone={}&forecast_days=5{}&current=temperature_2m,relative_humidity_2m,apparent_temperature,is_day,weather_code,wind_speed_10m,wind_direction_10m,wind_gusts_10m,uv_index&hourly=temperature_2m,precipitation_probability,weather_code&forecast_hours=8&daily=weather_code,temperature_2m_max,temperature_2m_min,precipitation_probability_max,sunrise,sunset",
        cfg.lat, cfg.lon, urlenc(&cfg.tz), tu
    );
    let mut ok = false;
    if let Some(txt) = curl(&url, 12) {
        if let Some(j) = parse_json(&txt) { ok = apply_openmeteo(cfg, &j, st); }
    }
    if !ok {
        let wurl = format!("https://wttr.in/{},{}?format=j1", cfg.lat, cfg.lon);
        if let Some(txt) = curl(&wurl, 12) {
            if let Some(j) = parse_json(&txt) { ok = apply_wttr(cfg, &j, st); }
        }
    }
    if ok {
        let aurl = format!(
            "https://air-quality-api.open-meteo.com/v1/air-quality?latitude={}&longitude={}&timezone={}&current=pm2_5",
            cfg.lat, cfg.lon, urlenc(&cfg.tz)
        );
        if let Some(at) = curl(&aurl, 10) {
            if let Some(aj) = parse_json(&at) {
                if let Some(pm) = aj.get("current").and_then(|c| c.get("pm2_5")).and_then(|v| v.f()) {
                    st.pm25 = pm.round() as i32; st.air_desc = aqi_label(pm).into(); st.has_air = true;
                }
            }
        }
        cache_write("weather.tsv", &weather_cache_lines(st));
    } else if let Some(c) = cache_read("weather.tsv") {
        apply_weather_cache(&c, st);
        eprintln!("weather: serving cached data");
    }
}

// ------------------------------------------------------------------ stocks
fn stock_line(tag: &str, s: &Stock) -> String {
    format!("{}\t{}\t{}\t{:.2}\t{:.2}\t{:.2}\t{}\n", tag, s.name, s.sym, s.value, s.chg, s.pct, s.spark.iter().map(|v| v.to_string()).collect::<Vec<_>>().join(","))
}

fn stocks_cache_lines(st: &State) -> String {
    let mut o = String::new();
    for s in &st.idx { o.push_str(&stock_line("idx", s)); }
    for s in &st.stk { o.push_str(&stock_line("stk", s)); }
    for s in &st.win { o.push_str(&stock_line("win", s)); }
    for s in &st.lose { o.push_str(&stock_line("lose", s)); }
    o
}

fn apply_stocks_cache(text: &str, st: &mut State) {
    let mut idx = Vec::new();
    let mut stk = Vec::new();
    let mut win = Vec::new();
    let mut lose = Vec::new();
    for line in text.lines() {
        let f: Vec<&str> = line.split('\t').collect();
        if f.len() < 7 { continue; }
        let spark: Vec<i32> = f[6].split(',').filter_map(|v| v.parse::<i32>().ok()).collect();
        let s = Stock { name: f[1].into(), sym: f[2].into(), value: f[3].parse().unwrap_or(0.0), chg: f[4].parse().unwrap_or(0.0), pct: f[5].parse().unwrap_or(0.0), spark };
        match f[0] {
            "idx" => idx.push(s), "stk" => stk.push(s), "win" => win.push(s), "lose" => lose.push(s), _ => {}
        }
    }
    if !idx.is_empty() { st.idx = idx; }
    if !stk.is_empty() { st.stk = stk; }
    if !win.is_empty() { st.win = win; }
    if !lose.is_empty() { st.lose = lose; }
}

fn quote_from_chart(j: &J, sym: &str, label: &str) -> Option<Stock> {
    let res = j.get("chart").and_then(|v| v.get("result")).and_then(|v| v.arr()).and_then(|a| a.first())?;
    let meta = res.get("meta")?;
    let price = meta.get("regularMarketPrice").and_then(|v| v.f()).unwrap_or(0.0);
    let prev = meta.get("chartPreviousClose").or_else(|| meta.get("previousClose")).and_then(|v| v.f()).unwrap_or(price);
    let closes: Vec<f64> = res.get("indicators").and_then(|v| v.get("quote")).and_then(|v| v.arr()).and_then(|a| a.first())
        .and_then(|q| q.get("close")).and_then(|v| v.arr()).map(|a| a.iter().filter_map(|v| v.f()).collect()).unwrap_or_default();
    if price <= 0.0 { return None; }
    let pct = if prev > 0.0 { (price - prev) / prev * 100.0 } else { 0.0 };
    Some(Stock { name: label.into(), sym: sym.into(), value: price, chg: price - prev, pct, spark: downsample(&closes, 16) })
}

fn clean_label(sym: &str) -> String {
    sym.trim_start_matches('^').split('.').next().unwrap_or(sym).to_string()
}

fn fetch_stocks(cfg: &Config, st: &mut State) {
    // universe = watchlist + winners/losers universe (deduped)
    let mut syms_all: Vec<String> = Vec::new();
    for (s, _) in &cfg.stocks { if !syms_all.contains(s) { syms_all.push(s.clone()); } }
    for s in &cfg.universe { if !syms_all.contains(s) { syms_all.push(s.clone()); } }
    if syms_all.is_empty() { return; }
    let mut found: Vec<(String, Stock)> = Vec::new();
    let mut mkt_state = String::new();
    // Yahoo spark accepts ~10 symbols comfortably; fetch in chunks of 10
    for chunk in syms_all.chunks(10) {
        let enc: Vec<String> = chunk.iter().map(|s| urlenc(s)).collect();
        let url = format!("https://query1.finance.yahoo.com/v7/finance/spark?symbols={}&range=1d&interval=5m", enc.join(","));
        if let Some(txt) = curl(&url, 10) {
            if let Some(j) = parse_json(&txt) {
                if let Some(res) = j.get("spark").and_then(|v| v.get("result")).and_then(|v| v.arr()) {
                    for r in res {
                        let Some(sym) = r.get("symbol").and_then(|v| v.s()) else { continue };
                        if found.iter().any(|(k, _)| k == sym) { continue; }
                        let Some(resp) = r.get("response").and_then(|v| v.arr()).and_then(|a| a.first()) else { continue };
                        let Some(meta) = resp.get("meta") else { continue };
                        if mkt_state.is_empty() {
                            if let Some(ms) = meta.get("marketState").and_then(|v| v.s()) {
                                mkt_state = match ms { "REGULAR" => "OPEN", "PRE" | "PREPRE" => "PRE", "POST" | "POSTPOST" => "POST", _ => "CLOSED" }.into();
                            }
                        }
                        let price = meta.get("regularMarketPrice").and_then(|v| v.f()).unwrap_or(0.0);
                        let prev = meta.get("chartPreviousClose").or_else(|| meta.get("previousClose")).and_then(|v| v.f()).unwrap_or(price);
                        let closes: Vec<f64> = resp.get("indicators").and_then(|v| v.get("quote")).and_then(|v| v.arr())
                            .and_then(|a| a.first()).and_then(|q| q.get("close")).and_then(|v| v.arr())
                            .map(|a| a.iter().filter_map(|v| v.f()).collect()).unwrap_or_default();
                        if price <= 0.0 { continue; }
                        let pct = if prev > 0.0 { (price - prev) / prev * 100.0 } else { 0.0 };
                        let label = cfg.stocks.iter().find(|(s, _)| s == sym).map(|(_, l)| l.clone()).unwrap_or_else(|| clean_label(sym));
                        found.push((sym.to_string(), Stock { name: label, sym: sym.to_string(), value: price, chg: price - prev, pct, spark: downsample(&closes, 16) }));
                    }
                }
            }
        }
    }
    // fallback for up to 4 missing symbols: Yahoo v8 chart on the alternate host
    let mut tries = 0;
    for sym in &syms_all {
        if found.iter().any(|(k, _)| k == sym) { continue; }
        if tries >= 4 { break; }
        tries += 1;
        let u = format!("https://query2.finance.yahoo.com/v8/finance/chart/{}?range=1d&interval=5m", urlenc(sym));
        if let Some(txt) = curl(&u, 4) {
            if let Some(j) = parse_json(&txt) {
                if let Some(s) = quote_from_chart(&j, sym, &clean_label(sym)) { found.push((sym.clone(), s)); }
            }
        }
    }
    if found.is_empty() {
        if let Some(c) = cache_read("stocks.tsv") { apply_stocks_cache(&c, st); eprintln!("stocks: serving cached data"); }
        return;
    }
    let mut idx = Vec::new();
    let mut stk = Vec::new();
    for (sym, _) in &cfg.stocks {
        if let Some((_, s)) = found.iter().find(|(k, _)| k == sym) {
            if sym.starts_with('^') { idx.push(s.clone()); } else { stk.push(s.clone()); }
        }
    }
    let mut movers: Vec<Stock> = found.iter().filter(|(sym, _)| !sym.starts_with('^')).map(|(_, s)| s.clone()).collect();
    movers.sort_by(|a, b| b.pct.partial_cmp(&a.pct).unwrap_or(std::cmp::Ordering::Equal));
    let win: Vec<Stock> = movers.iter().take(12).cloned().collect();
    let lose: Vec<Stock> = movers.iter().rev().take(12).cloned().collect();
    if !idx.is_empty() { st.idx = idx; }
    if !stk.is_empty() { st.stk = stk; }
    if !win.is_empty() { st.win = win; }
    if !lose.is_empty() { st.lose = lose; }
    if !mkt_state.is_empty() { st.mkt_state = mkt_state; }
    cache_write("stocks.tsv", &stocks_cache_lines(st));
}

// ------------------------------------------------------------------ stock detail (/stock)
static DETAIL_CACHE: OnceLock<Mutex<HashMap<String, (i64, String)>>> = OnceLock::new();

fn label_for_ts(ts: i64, range: &str, tz_off: i64) -> String {
    let (wd, y, m, d, hh, mm, _) = local_parts(ts, tz_off);
    match range {
        "1d" => format!("{:02}:{:02}", hh, mm),
        "1w" => DAYS[wd].to_string(),
        "1m" => format!("{:02} {}", d, MONTHS[(m - 1) as usize]),
        _ => format!("{} '{}", MONTHS[(m - 1) as usize], (y % 100 + 100) % 100),
    }
}

fn build_detail_tsv(cfg: &Config, sym: &str, range: &str, j: &J) -> Option<String> {
    let res = j.get("chart").and_then(|v| v.get("result")).and_then(|v| v.arr()).and_then(|a| a.first())?;
    let meta = res.get("meta")?;
    let ts = res.get("timestamp").and_then(|v| v.arr()).unwrap_or(&[]);
    let quote = res.get("indicators").and_then(|v| v.get("quote")).and_then(|v| v.arr()).and_then(|a| a.first());
    let closes: Vec<f64> = quote.and_then(|q| q.get("close")).and_then(|v| v.arr()).map(|a| a.iter().filter_map(|v| v.f()).collect()).unwrap_or_default();
    let opens: Vec<f64> = quote.and_then(|q| q.get("open")).and_then(|v| v.arr()).map(|a| a.iter().filter_map(|v| v.f()).collect()).unwrap_or_default();
    let highs: Vec<f64> = quote.and_then(|q| q.get("high")).and_then(|v| v.arr()).map(|a| a.iter().filter_map(|v| v.f()).collect()).unwrap_or_default();
    let lows: Vec<f64> = quote.and_then(|q| q.get("low")).and_then(|v| v.arr()).map(|a| a.iter().filter_map(|v| v.f()).collect()).unwrap_or_default();
    if closes.len() < 2 { return None; }
    let price = meta.get("regularMarketPrice").and_then(|v| v.f()).unwrap_or(*closes.last().unwrap());
    let prev_close = meta.get("chartPreviousClose").or_else(|| meta.get("previousClose")).and_then(|v| v.f()).unwrap_or(closes[0]);
    let open = meta.get("regularMarketOpen").and_then(|v| v.f()).or_else(|| opens.first().cloned()).unwrap_or(prev_close);
    let high = meta.get("regularMarketDayHigh").and_then(|v| v.f()).unwrap_or_else(|| highs.iter().cloned().fold(f64::NEG_INFINITY, f64::max).max(price));
    let low = meta.get("regularMarketDayLow").and_then(|v| v.f()).unwrap_or_else(|| lows.iter().cloned().fold(f64::INFINITY, f64::min).min(price));
    let vol = meta.get("regularMarketVolume").and_then(|v| v.f()).unwrap_or(0.0);
    let range_hi = meta.get("fiftyTwoWeekHigh").and_then(|v| v.f()).unwrap_or_else(|| closes.iter().cloned().fold(f64::NEG_INFINITY, f64::max));
    let range_lo = meta.get("fiftyTwoWeekLow").and_then(|v| v.f()).unwrap_or_else(|| closes.iter().cloned().fold(f64::INFINITY, f64::min));
    let pct = if prev_close > 0.0 { (price - prev_close) / prev_close * 100.0 } else { 0.0 };
    let chg = price - prev_close;
    // scale chart points including prev_close so the dashed baseline sits inside the plot
    let lo_s = closes.iter().cloned().fold(prev_close.min(price), f64::min);
    let hi_s = closes.iter().cloned().fold(prev_close.max(price), f64::max);
    let rng = if hi_s > lo_s { hi_s - lo_s } else { 1.0 };
    let npts = 56.min(closes.len());
    let mut pts: Vec<i32> = Vec::with_capacity(npts);
    for i in 0..npts {
        let idx = i * (closes.len() - 1) / (npts - 1);
        pts.push((((closes[idx] - lo_s) / rng) * 100.0).round() as i32);
    }
    let prev_pt = (((prev_close - lo_s) / rng) * 100.0).round() as i32;
    let n_ts = ts.len();
    let t0 = ts.first().map(|v| v.i()).unwrap_or(now_epoch());
    let t1 = ts.last().map(|v| v.i()).unwrap_or(now_epoch());
    let tm = if n_ts > 0 { ts[n_ts / 2].i() } else { (t0 + t1) / 2 };
    let name = cfg.stocks.iter().find(|(s, _)| s == sym).map(|(_, l)| l.clone()).unwrap_or_else(|| sym.to_string());
    let mut o = String::new();
    o.push_str(&format!("name\t{}\n", name));
    o.push_str(&format!("sym\t{}\n", sym));
    o.push_str(&format!("price\t{:.2}\nprev_close\t{:.2}\nopen\t{:.2}\nhigh\t{:.2}\nlow\t{:.2}\n", price, prev_close, open, high, low));
    o.push_str(&format!("pct\t{:.2}\nchg\t{:.2}\nvol\t{:.0}\nrange_hi\t{:.2}\nrange_lo\t{:.2}\n", pct, chg, vol, range_hi, range_lo));
    o.push_str(&format!("prev_pt\t{}\n", prev_pt));
    o.push_str(&format!("pts\t{}\n", pts.iter().map(|v| v.to_string()).collect::<Vec<_>>().join(",")));
    o.push_str(&format!("labels\t{}\t{}\t{}\n", label_for_ts(t0, range, cfg.tz_offset_secs), label_for_ts(tm, range, cfg.tz_offset_secs), label_for_ts(t1, range, cfg.tz_offset_secs)));
    o.push_str(&format!("updated\t{}\n", now_epoch()));
    Some(o)
}

fn safe_name(sym: &str) -> String {
    sym.chars().map(|c| if c.is_ascii_alphanumeric() || c == '.' { c } else { '_' }).collect()
}

fn fetch_stock_detail(cfg: &Config, sym: &str, range: &str) -> Option<String> {
    let range = match range { "1w" => "1w", "1m" => "1m", "1y" => "1y", _ => "1d" };
    let key = format!("{}|{}", sym, range);
    let cache = DETAIL_CACHE.get_or_init(|| Mutex::new(HashMap::new()));
    {
        let g = cache.lock().unwrap();
        if let Some((t, v)) = g.get(&key) {
            if now_epoch() - *t < 15 { return Some(v.clone()); }
        }
    }
    let (yr, iv) = match range { "1d" => ("1d", "5m"), "1w" => ("5d", "30m"), "1m" => ("1mo", "1d"), _ => ("1y", "1wk") };
    let mut body: Option<String> = None;
    for host in ["query1.finance.yahoo.com", "query2.finance.yahoo.com"] {
        let url = format!("https://{}/v8/finance/chart/{}?range={}&interval={}&includePrePost=false", host, urlenc(sym), yr, iv);
        if let Some(txt) = curl(&url, 10) {
            if let Some(j) = parse_json(&txt) {
                if let Some(tsv) = build_detail_tsv(cfg, sym, range, &j) { body = Some(tsv); break; }
            }
        }
    }
    let cname = format!("stock-{}-{}.tsv", safe_name(sym), range);
    if body.is_none() {
        if let Some(c) = cache_read(&cname) { body = Some(c); eprintln!("stock {}: serving cached detail", sym); }
    }
    if let Some(b) = body {
        cache.lock().unwrap().insert(key, (now_epoch(), b.clone()));
        cache_write(&cname, &b);
        Some(b)
    } else { None }
}

// ------------------------------------------------------------------ ICS calendar
fn parse_ics_dt(v: &str, tz_off: i64) -> Option<i64> {
    let v = v.trim();
    let (date, time) = v.split_once('T')?;
    if date.len() < 8 || time.len() < 6 { return None; }
    let y: i32 = date.get(0..4)?.parse().ok()?;
    let m: u32 = date.get(4..6)?.parse().ok()?;
    let d: u32 = date.get(6..8)?.parse().ok()?;
    let hh: i64 = time.get(0..2)?.parse().ok()?;
    let mm: i64 = time.get(2..4)?.parse().ok()?;
    let ss: i64 = time.get(4..6)?.parse().ok()?;
    let local = days_from_civil(y, m, d) * 86400 + hh * 3600 + mm * 60 + ss;
    if v.ends_with('Z') { Some(local) } else { Some(local - tz_off) }
}

fn unescape_ics(s: &str) -> String {
    s.replace("\\,", ",").replace("\\;", ";").replace("\\n", " ").replace("\\N", " ").replace("\\\\", "\\")
}

fn parse_ics(text: &str, now: i64, tz_off: i64) -> Vec<(i64, String)> {
    let mut lines: Vec<String> = Vec::new();
    for raw in text.replace("\r\n", "\n").split('\n') {
        if raw.starts_with(' ') || raw.starts_with('\t') {
            if let Some(last) = lines.last_mut() { last.push_str(&raw[1..]); }
        } else { lines.push(raw.to_string()); }
    }
    let mut evs: Vec<(i64, String, String)> = Vec::new();
    let mut in_ev = false;
    let mut dtstart: Option<i64> = None;
    let mut summary = String::new();
    let mut rrule = String::new();
    let mut cancelled = false;
    for l in lines {
        if l == "BEGIN:VEVENT" { in_ev = true; dtstart = None; summary.clear(); rrule.clear(); cancelled = false; continue; }
        if l == "END:VEVENT" {
            if in_ev && !cancelled { if let Some(s) = dtstart { evs.push((s, summary.clone(), rrule.clone())); } }
            in_ev = false; continue;
        }
        if !in_ev { continue; }
        if let Some(v) = l.strip_prefix("DTSTART") {
            if let Some((_, val)) = v.split_once(':') { dtstart = parse_ics_dt(val, tz_off); }
        } else if let Some(v) = l.strip_prefix("SUMMARY") {
            if let Some((_, val)) = v.split_once(':') { summary = unescape_ics(val); }
        } else if let Some(v) = l.strip_prefix("RRULE") {
            if let Some((_, val)) = v.split_once(':') { rrule = val.to_string(); }
        } else if l.starts_with("STATUS:CANCELLED") { cancelled = true; }
    }
    let mut out: Vec<(i64, String)> = Vec::new();
    for (start, title, rule) in evs {
        let mut occs = vec![start];
        if rule.contains("FREQ=DAILY") || rule.contains("FREQ=WEEKLY") {
            let step = if rule.contains("FREQ=WEEKLY") { 7 * 86400 } else { 86400 };
            let mut t = start; let mut n = 0;
            while t < now - step && n < 400 { t += step; n += 1; }
            for _ in 0..8 { if t >= now - 3600 && t <= now + 2 * 86400 { occs.push(t); } t += step; }
        }
        for t in occs { if t >= now - 3600 && t <= now + 2 * 86400 { out.push((t, title.clone())); } }
    }
    out.sort_by_key(|x| x.0);
    out
}

fn cal_cache_lines(st: &State) -> String {
    let mut o = String::new();
    for c in &st.cal { o.push_str(&format!("cal\t{}\t{}\n", c.time, c.title)); }
    o
}

fn apply_cal_cache(text: &str, st: &mut State) {
    let mut cal = Vec::new();
    for line in text.lines() {
        let f: Vec<&str> = line.split('\t').collect();
        if f.len() >= 3 && f[0] == "cal" { cal.push(Cal { time: f[1].into(), title: f[2].into() }); }
    }
    if !cal.is_empty() { st.cal = cal; }
}

fn fetch_calendar(cfg: &Config, st: &mut State) {
    if cfg.ics.is_empty() { return; }
    let now = now_epoch();
    let tz_off = if st.tz_offset_secs != 0 { st.tz_offset_secs } else { cfg.tz_offset_secs };
    let today = (now + tz_off).div_euclid(86400);
    let mut all: Vec<(i64, String)> = Vec::new();
    let mut any = false;
    for url in &cfg.ics {
        let u = if let Some(r) = url.strip_prefix("webcal://") { format!("https://{}", r) } else { url.clone() };
        if let Some(txt) = curl(&u, 15) { any = true; all.extend(parse_ics(&txt, now, tz_off)); }
    }
    if !any && st.cal.is_empty() {
        if let Some(c) = cache_read("calendar.tsv") { apply_cal_cache(&c, st); eprintln!("calendar: serving cached data"); }
        return;
    }
    all.sort_by_key(|x| x.0);
    let mut cal = Vec::new();
    for (t, title) in all {
        if cal.len() >= 8 { break; }
        let (wd, _, _, _, hh, mm, _) = local_parts(t, tz_off);
        let day = (t + tz_off).div_euclid(86400);
        let time = if day == today { format!("{:02}:{:02}", hh, mm) } else { format!("{} {:02}:{:02}", DAYS[wd], hh, mm) };
        cal.push(Cal { time, title });
    }
    st.cal = cal;
    cache_write("calendar.tsv", &cal_cache_lines(st));
}

// ------------------------------------------------------------------ PC telemetry
#[cfg(windows)]
mod win {
    #[repr(C)] pub struct FILETIME { pub lo: u32, pub hi: u32 }
    #[repr(C)]
    pub struct MEMORYSTATUSEX {
        pub len: u32, pub load: u32, pub total_phys: u64, pub avail_phys: u64,
        pub total_page: u64, pub avail_page: u64, pub total_virt: u64, pub avail_virt: u64, pub avail_ext: u64,
    }
    #[repr(C)]
    pub struct SYSTEM_POWER_STATUS { pub ac: u8, pub flag: u8, pub percent: u8, pub saver: u8, pub life: u32, pub full_life: u32 }
    #[link(name = "kernel32")]
    extern "system" {
        pub fn GetSystemTimes(idle: *mut FILETIME, kernel: *mut FILETIME, user: *mut FILETIME) -> i32;
        pub fn GlobalMemoryStatusEx(buf: *mut MEMORYSTATUSEX) -> i32;
        pub fn GetTickCount64() -> u64;
        pub fn GetSystemPowerStatus(buf: *mut SYSTEM_POWER_STATUS) -> i32;
        pub fn GetDiskFreeSpaceExW(dir: *const u16, free: *mut u64, total: *mut u64, total_free: *mut u64) -> i32;
    }
    pub fn ft(f: &FILETIME) -> u64 { ((f.hi as u64) << 32) | f.lo as u64 }
}

struct PcSampler {
    idle: u64, kernel: u64, user: u64, ticks: u64, cpu_temp: i32,
    last_rx: u64, last_tx: u64, last_net_ms: i64,
    net_rx_mbps: f64, net_tx_mbps: f64, top_proc: String,
    cpu_name: String, cpu_cores: i32, cpu_threads: i32,
    ram_spec: String, pc_model: String, gpu_fallback: String,
    wifi_ssid: String, wifi_mbps: i32,
}

fn clean_cpu_name(raw: &str) -> String {
    let mut s = raw.trim().to_string();
    for p in ["14th Gen ", "13th Gen ", "12th Gen ", "11th Gen ", "Intel(R) Core(TM) ", "Intel(R) ", "AMD "] {
        if let Some(rest) = s.strip_prefix(p) { s = rest.to_string(); }
    }
    for p in ["Intel(R) Core(TM) ", "Core(TM) "] {
        if let Some(rest) = s.strip_prefix(p) { s = rest.to_string(); }
    }
    if let Some((a, _)) = s.split_once(" w/ ") { s = a.to_string(); }
    if let Some((a, _)) = s.split_once(" @") { s = a.to_string(); }
    if let Some((a, _)) = s.split_once(" with ") { s = a.to_string(); }
    s.trim().chars().take(28).collect()
}

fn clean_pc_model(mfg: &str, mdl: &str) -> String {
    let m = mdl.trim();
    if m.is_empty() || m.eq_ignore_ascii_case("System Product Name") || m.eq_ignore_ascii_case("To be filled by O.E.M.") {
        return env::var("COMPUTERNAME").unwrap_or_else(|_| "Windows PC".into());
    }
    let clean = m.replace("Victus by HP Gaming Laptop ", "HP Victus ")
        .replace("Victus by HP Laptop ", "HP Victus ")
        .replace("ROG ", "ASUS ROG ");
    let out = if clean.to_lowercase().contains(&mfg.trim().to_lowercase()) || mfg.trim().is_empty() {
        clean
    } else {
        format!("{} {}", mfg.trim(), clean)
    };
    out.chars().take(30).collect()
}

impl PcSampler {
    fn new() -> Self {
        let mut s = PcSampler {
            idle: 0, kernel: 0, user: 0, ticks: 0, cpu_temp: 0,
            last_rx: 0, last_tx: 0, last_net_ms: 0,
            net_rx_mbps: 0.0, net_tx_mbps: 0.0, top_proc: String::new(),
            cpu_name: String::new(), cpu_cores: 0, cpu_threads: 0,
            ram_spec: String::new(), pc_model: String::new(), gpu_fallback: String::new(),
            wifi_ssid: String::new(), wifi_mbps: 0,
        };
        s.probe_hw();
        s
    }

    #[cfg(windows)]
    fn probe_hw(&mut self) {
        let script = r#"
$c = Get-CimInstance Win32_Processor | Select-Object -First 1 Name,NumberOfCores,NumberOfLogicalProcessors
$m = Get-CimInstance Win32_PhysicalMemory | Select-Object -First 1 SMBIOSMemoryType,ConfiguredClockSpeed,Speed
$cs = Get-CimInstance Win32_ComputerSystem | Select-Object -First 1 Manufacturer,Model
$g = Get-CimInstance Win32_VideoController | Where-Object { $_.Name -notmatch 'Basic|Remote|Virtual' } | Sort-Object AdapterRAM -Descending | Select-Object -First 1 Name,AdapterRAM
$mt = if ($m.SMBIOSMemoryType) { [int]$m.SMBIOSMemoryType } else { 0 }
$spd = if ($m.ConfiguredClockSpeed -gt 0) { [int]$m.ConfiguredClockSpeed } elseif ($m.Speed -gt 0) { [int]$m.Speed } else { 0 }
$vgb = if ($g.AdapterRAM -gt 0) { [math]::Round([double]$g.AdapterRAM / 1GB, 0) } else { 0 }
Write-Output ("$($c.Name)`t$($c.NumberOfCores)`t$($c.NumberOfLogicalProcessors)`t$mt`t$spd`t$($cs.Manufacturer)`t$($cs.Model)`t$($g.Name)`t$vgb")
"#;
        if let Some(o) = run_hidden(Command::new("powershell").args(["-NoProfile", "-NonInteractive", "-Command", script])) {
            let txt = String::from_utf8_lossy(&o.stdout);
            let f: Vec<&str> = txt.trim().split('\t').collect();
            if f.len() >= 9 {
                let cn = clean_cpu_name(f[0]);
                if !cn.is_empty() { self.cpu_name = cn; }
                self.cpu_cores = f[1].trim().parse().unwrap_or(0);
                self.cpu_threads = f[2].trim().parse().unwrap_or(0);
                let mt: i32 = f[3].trim().parse().unwrap_or(0);
                let spd: i32 = f[4].trim().parse().unwrap_or(0);
                let kind = match mt {
                    24 => "DDR3", 26 => "DDR4", 27 => "LPDDR", 28 => "LPDDR2",
                    29 => "LPDDR3", 30 => "LPDDR4", 34 => "DDR5", 35 => "LPDDR5", _ => "RAM",
                };
                if spd > 0 { self.ram_spec = format!("{}-{}", kind, spd); }
                else if mt > 0 { self.ram_spec = kind.into(); }
                self.pc_model = clean_pc_model(f[5], f[6]);
                let gn = f[7].trim().trim_start_matches("NVIDIA ").trim_start_matches("GeForce ");
                let vgb: i64 = f[8].trim().parse().unwrap_or(0);
                if !gn.is_empty() {
                    self.gpu_fallback = if vgb > 0 { format!("{} · {} GB", gn, vgb) } else { gn.to_string() };
                }
            }
        }
        if self.cpu_threads <= 0 {
            self.cpu_threads = env::var("NUMBER_OF_PROCESSORS").ok().and_then(|s| s.parse().ok()).unwrap_or(0);
        }
        if self.pc_model.is_empty() {
            self.pc_model = env::var("COMPUTERNAME").unwrap_or_else(|_| "Windows PC".into());
        }
        eprintln!("hw: cpu='{}' ({}c/{}t) ram='{}' model='{}' gpu_fb='{}'",
            self.cpu_name, self.cpu_cores, self.cpu_threads, self.ram_spec, self.pc_model, self.gpu_fallback);
    }
    #[cfg(not(windows))]
    fn probe_hw(&mut self) {}

    #[cfg(windows)]
    fn cpu_load(&mut self) -> i32 {
        use win::*;
        let (mut i, mut k, mut u) = (FILETIME { lo: 0, hi: 0 }, FILETIME { lo: 0, hi: 0 }, FILETIME { lo: 0, hi: 0 });
        unsafe { if GetSystemTimes(&mut i, &mut k, &mut u) == 0 { return 0; } }
        let (ni, nk, nu) = (ft(&i), ft(&k), ft(&u));
        let mut load = 0;
        if self.kernel != 0 && nk >= self.kernel && nu >= self.user {
            let dk = nk - self.kernel; let du = nu - self.user; let di = ni.saturating_sub(self.idle);
            let total = dk + du;
            if total > 0 { load = ((total.saturating_sub(di)) as f64 / total as f64 * 100.0).round() as i32; }
        }
        self.idle = ni; self.kernel = nk; self.user = nu;
        load.clamp(0, 100)
    }
    #[cfg(not(windows))]
    fn cpu_load(&mut self) -> i32 { 0 }

    #[cfg(windows)]
    fn sample_win(&mut self, cfg: &Config, pc: &mut Pc) {
        use win::*;
        pc.cpu_load = self.cpu_load();
        unsafe {
            let mut ms = MEMORYSTATUSEX { len: std::mem::size_of::<MEMORYSTATUSEX>() as u32, load: 0, total_phys: 0, avail_phys: 0, total_page: 0, avail_page: 0, total_virt: 0, avail_virt: 0, avail_ext: 0 };
            if GlobalMemoryStatusEx(&mut ms) != 0 {
                let total = ms.total_phys as f64 / 1073741824.0;
                let used = (ms.total_phys - ms.avail_phys) as f64 / 1073741824.0;
                pc.ram_total = total; pc.ram_used = used; pc.ram_pct = ((used / total) * 100.0).round() as i32;
            }
            let mut ps = SYSTEM_POWER_STATUS { ac: 1, flag: 0, percent: 100, saver: 0, life: 0, full_life: 0 };
            if GetSystemPowerStatus(&mut ps) != 0 {
                pc.ac = if ps.ac == 1 { 1 } else { 0 };
                pc.battery = if ps.percent <= 100 { ps.percent as i32 } else { 100 };
            }
            let root: Vec<u16> = "C:\\\0".encode_utf16().collect();
            let (mut free, mut total, mut total_free) = (0u64, 0u64, 0u64);
            if GetDiskFreeSpaceExW(root.as_ptr(), &mut free, &mut total, &mut total_free) != 0 && total > 0 {
                pc.disk_pct = (((total - total_free) as f64 / total as f64) * 100.0).round() as i32;
                pc.disk_total_gb = total as f64 / 1073741824.0;
                pc.disk_used_gb = (total - total_free) as f64 / 1073741824.0;
            }
            let secs = GetTickCount64() / 1000;
            let (d, h, m) = (secs / 86400, (secs % 86400) / 3600, (secs % 3600) / 60);
            pc.uptime = if d > 0 { format!("{}d {}h", d, h) } else { format!("{}h {}m", h, m) };
        }
        let now_s = now_epoch();
        let last_client = LAST_CLIENT_EPOCH.load(Ordering::Relaxed);
        let client_active = last_client == 0 || (now_s - last_client) <= 30;
        let pc_viewed = (now_s - LAST_PC_VIEW_EPOCH.load(Ordering::Relaxed)) <= 12;
        self.ticks += 1;
        let gpu_div = if !client_active {
            0
        } else if pc_viewed && pc.ac == 1 {
            1
        } else {
            3
        };
        if gpu_div > 0 && (self.ticks % gpu_div == 1 || gpu_div == 1) {
            if let Some(o) = run_hidden(Command::new("nvidia-smi").args([
                "--query-gpu=name,memory.total,memory.used,temperature.gpu,utilization.gpu,power.draw,clocks.current.graphics,fan.speed",
                "--format=csv,noheader,nounits"])) {
                if o.status.success() {
                    let s = String::from_utf8_lossy(&o.stdout);
                    if let Some(line) = s.lines().next() {
                        let p: Vec<&str> = line.split(',').map(|x| x.trim()).collect();
                        if p.len() >= 8 {
                            let mut nm = p[0].trim_start_matches("NVIDIA ").trim_start_matches("GeForce ").to_string();
                            if let Some(x) = nm.strip_suffix(" Laptop GPU") { nm = format!("{} Laptop", x); }
                            let mt: f64 = p[1].parse::<f64>().unwrap_or(0.0) / 1024.0;
                            pc.gpu_name = format!("{}  ·  {:.0} GB", nm, mt);
                            pc.gpu_mem_total = mt;
                            pc.gpu_mem_used = p[2].parse::<f64>().unwrap_or(0.0) / 1024.0;
                            pc.gpu_temp = p[3].parse::<f64>().unwrap_or(0.0).round() as i32;
                            pc.gpu_load = p[4].parse::<f64>().unwrap_or(0.0).round() as i32;
                            pc.gpu_power = p[5].parse::<f64>().unwrap_or(0.0).round() as i32;
                            pc.gpu_clock = p[6].parse::<f64>().unwrap_or(0.0).round() as i32;
                            pc.gpu_fan = p[7].parse::<f64>().unwrap_or(0.0).round() as i32;
                        }
                    }
                }
            }
        }
        pc.cpu_name = if !cfg.cpu_name.is_empty() { cfg.cpu_name.clone() } else { self.cpu_name.clone() };
        pc.cpu_cores = if cfg.cpu_cores > 0 { cfg.cpu_cores } else { self.cpu_cores };
        pc.cpu_threads = if cfg.cpu_threads > 0 { cfg.cpu_threads } else { self.cpu_threads };
        pc.ram_spec = self.ram_spec.clone();
        pc.pc_model = self.pc_model.clone();
        if pc.gpu_name.is_empty() && !self.gpu_fallback.is_empty() {
            pc.gpu_name = self.gpu_fallback.clone();
        }
        if client_active && self.ticks % 5 == 1 {
            let mut got = false;
            if cfg.lhm {
                let script = "(Get-CimInstance -Namespace root/LibreHardwareMonitor -ClassName Sensor -Filter \"SensorType='Temperature' AND Name='CPU Package'\" -ErrorAction SilentlyContinue | Select-Object -First 1).Value";
                if let Some(o) = run_hidden(Command::new("powershell").args(["-NoProfile", "-NonInteractive", "-Command", script])) {
                    if let Ok(v) = String::from_utf8_lossy(&o.stdout).trim().parse::<f64>() { self.cpu_temp = v.round() as i32; got = true; }
                }
            }
            if !got {
                let script = "(Get-CimInstance -Namespace root/wmi -ClassName MSAcpi_ThermalZoneTemperature -ErrorAction SilentlyContinue | Select-Object -First 1).CurrentTemperature";
                if let Some(o) = run_hidden(Command::new("powershell").args(["-NoProfile", "-NonInteractive", "-Command", script])) {
                    if let Ok(k10) = String::from_utf8_lossy(&o.stdout).trim().parse::<f64>() {
                        let c = (k10 - 2732.0) / 10.0;
                        if c > 15.0 && c < 115.0 { self.cpu_temp = c.round() as i32; }
                    }
                }
            }
        }
        if client_active && self.ticks % 4 == 1 {
            let ps = "$n=(Get-NetAdapterStatistics | Where-Object {$_.ReceivedBytes -gt 0} | Measure-Object ReceivedBytes,SentBytes -Sum); $rx=[uint64]($n[0].Sum); $tx=[uint64]($n[1].Sum); $p=(Get-Process | Sort-Object WorkingSet64 -Descending | Select-Object -First 1); Write-Output \"$rx`t$tx`t$($p.ProcessName)\"";
            if let Some(o) = run_hidden(Command::new("powershell").args(["-NoProfile", "-NonInteractive", "-Command", ps])) {
                let out = String::from_utf8_lossy(&o.stdout);
                let parts: Vec<&str> = out.trim().split('\t').collect();
                if parts.len() >= 3 {
                    let rx: u64 = parts[0].trim().parse().unwrap_or(0);
                    let tx: u64 = parts[1].trim().parse().unwrap_or(0);
                    let now_ms = SystemTime::now().duration_since(UNIX_EPOCH).map(|d| d.as_millis() as i64).unwrap_or(0);
                    if self.last_net_ms > 0 && now_ms > self.last_net_ms && rx >= self.last_rx && tx >= self.last_tx {
                        let dt = (now_ms - self.last_net_ms) as f64 / 1000.0;
                        self.net_rx_mbps = ((rx - self.last_rx) as f64 * 8.0 / 1_000_000.0) / dt;
                        self.net_tx_mbps = ((tx - self.last_tx) as f64 * 8.0 / 1_000_000.0) / dt;
                    }
                    self.last_rx = rx; self.last_tx = tx; self.last_net_ms = now_ms;
                    self.top_proc = parts[2].trim().chars().take(22).collect();
                }
            }
            if let Some(o) = run_hidden(Command::new("netsh").args(["wlan", "show", "interfaces"])) {
                let out = String::from_utf8_lossy(&o.stdout);
                let mut ssid = String::new();
                let mut mbps = 0i32;
                for line in out.lines() {
                    if let Some((k, v)) = line.split_once(':') {
                        let kt = k.trim();
                        let vt = v.trim();
                        if kt == "SSID" { ssid = vt.chars().take(24).collect(); }
                        else if kt.starts_with("Receive rate") {
                            mbps = vt.split_whitespace().next().and_then(|x| x.parse::<f64>().ok()).unwrap_or(0.0).round() as i32;
                        }
                    }
                }
                self.wifi_ssid = ssid;
                self.wifi_mbps = mbps;
            }
        }
        pc.cpu_temp = self.cpu_temp;
        pc.net_rx_mbps = self.net_rx_mbps;
        pc.net_tx_mbps = self.net_tx_mbps;
        pc.top_proc = self.top_proc.clone();
        pc.wifi_ssid = self.wifi_ssid.clone();
        pc.wifi_mbps = self.wifi_mbps;
    }

    #[cfg(not(windows))]
    fn sample_win(&mut self, _cfg: &Config, pc: &mut Pc) {
        pc.ram_total = 24.0; pc.ram_used = 12.4; pc.ram_pct = 52;
        pc.battery = 92; pc.ac = 1; pc.disk_pct = 61; pc.uptime = "3d 4h".into();
    }
}

// ------------------------------------------------------------------ news (/news)
#[derive(Clone)]
struct NewsItem { source: String, age: String, title: String, summary: String, link: String }

static NEWS_CACHE: OnceLock<Mutex<HashMap<String, (i64, Vec<NewsItem>)>>> = OnceLock::new();

fn strip_tags(s: &str) -> String {
    let mut out = String::new();
    let mut in_tag = false;
    let b: Vec<char> = s.chars().collect();
    let mut i = 0;
    while i < b.len() {
        let c = b[i];
        if c == '<' { in_tag = true; i += 1; continue; }
        if c == '>' { in_tag = false; i += 1; continue; }
        if !in_tag { out.push(c); }
        i += 1;
    }
    let out = out.replace("&amp;", "&").replace("&lt;", "<").replace("&gt;", ">").replace("&quot;", "\"").replace("&#39;", "'").replace("&apos;", "'").replace("&nbsp;", " ").replace("&#8217;", "'").replace("&#8220;", "\"").replace("&#8221;", "\"");
    out.split_whitespace().collect::<Vec<_>>().join(" ")
}

fn cdata_text(raw: &str) -> String {
    let t = raw.trim();
    if let Some(a) = t.find("<![CDATA[") {
        let rest = &t[a + 9..];
        if let Some(b) = rest.find("]]>") { return rest[..b].to_string(); }
    }
    t.to_string()
}

fn xml_tag(block: &str, tag: &str) -> Option<String> {
    let open = format!("<{}", tag);
    let close = format!("</{}>", tag);
    let a = block.find(&open)?;
    let after = &block[a + open.len()..];
    let gt = after.find('>')?;
    let body_start = &after[gt + 1..];
    let b = body_start.find(&close)?;
    Some(cdata_text(&body_start[..b]))
}

fn parse_rfc822(pubdate: &str) -> Option<i64> {
    let t = pubdate.trim();
    let parts: Vec<&str> = t.split_whitespace().collect();
    if parts.len() < 5 { return None; }
    let d: u32 = parts[1].parse().ok()?;
    let m = MONTHS.iter().position(|x| x.eq_ignore_ascii_case(parts[2]))? as u32 + 1;
    let y: i32 = parts[3].parse().ok()?;
    let hm: Vec<&str> = parts[4].split(':').collect();
    if hm.len() < 2 { return None; }
    let hh: i64 = hm[0].parse().ok()?;
    let mm: i64 = hm[1].parse().ok()?;
    let ss: i64 = hm.get(2).and_then(|v| v.parse().ok()).unwrap_or(0);
    let mut off = 0i64;
    if let Some(tz) = parts.get(5) {
        let tz = tz.trim();
        if tz != "GMT" && tz != "UTC" && tz.len() >= 5 {
            let sign = if tz.starts_with('-') { -1 } else { 1 };
            let h: i64 = tz.get(1..3).and_then(|v| v.parse().ok()).unwrap_or(0);
            let m: i64 = tz.get(3..5).and_then(|v| v.parse().ok()).unwrap_or(0);
            off = sign * (h * 3600 + m * 60);
        }
    }
    Some(days_from_civil(y, m, d) * 86400 + hh * 3600 + mm * 60 + ss - off)
}

fn age_string(epoch: i64) -> String {
    let d = (now_epoch() - epoch).max(0);
    if d < 3600 { format!("{}m", (d / 60).max(1)) }
    else if d < 86400 { format!("{}h", d / 3600) }
    else { format!("{}d", d / 86400) }
}

fn news_feeds(cat: &str) -> Vec<(&'static str, &'static str)> {
    match cat {
        "auto" => vec![
            ("AUTOCAR INDIA", "https://www.autocarindia.com/rss/auto-news"),
            ("ET AUTO", "https://economictimes.indiatimes.com/industry/auto/rssfeeds/13358127.cms"),
            ("MOTORTREND", "https://www.motortrend.com/feed/"),
        ],
        "markets" => vec![
            ("ET MARKETS", "https://economictimes.indiatimes.com/markets/rssfeeds/1977021501.cms"),
            ("LIVEMINT MARKETS", "https://www.livemint.com/rss/markets"),
        ],
        "tech" => vec![
            ("ARS TECHNICA", "https://feeds.arstechnica.com/arstechnica/technology-lab"),
            ("HACKER NEWS", "https://hnrss.org/frontpage"),
        ],
        "macro" => vec![
            ("LIVEMINT ECONOMY", "https://www.livemint.com/rss/economy"),
            ("ET ECONOMY", "https://economictimes.indiatimes.com/economy/rssfeeds/1373380680.cms"),
        ],
        "global" => vec![
            ("BBC WORLD", "https://feeds.bbci.co.uk/news/world/rss.xml"),
            ("AL JAZEERA", "https://www.aljazeera.com/xml/rss/all.xml"),
        ],
        _ => vec![
            ("LIVEMINT BUSINESS", "https://www.livemint.com/rss/business"),
            ("ET BUSINESS", "https://economictimes.indiatimes.com/industry/rssfeeds/13352306.cms"),
        ],
    }
}

fn parse_rss(xml: &str, source_default: &str) -> Vec<NewsItem> {
    let mut items = Vec::new();
    let mut rest = xml;
    while let Some(a) = rest.find("<item") {
        let after = &rest[a..];
        let Some(end) = after.find("</item>") else { break };
        let block = &after[..end + 7];
        rest = &after[end + 7..];
        let title = xml_tag(block, "title").map(|t| strip_tags(&t)).unwrap_or_default();
        if title.is_empty() { continue; }
        let desc = xml_tag(block, "description").map(|t| strip_tags(&t)).unwrap_or_default();
        let link = xml_tag(block, "link").map(|t| strip_tags(&t)).unwrap_or_default();
        let src = xml_tag(block, "source").map(|t| strip_tags(&t)).filter(|s| !s.is_empty()).unwrap_or_else(|| source_default.to_string());
        let age = xml_tag(block, "pubDate").and_then(|p| parse_rfc822(&p)).map(age_string).unwrap_or_else(|| "now".into());
        let summary: String = desc.chars().take(200).collect();
        let title: String = title.chars().take(160).collect();
        items.push(NewsItem { source: src.chars().take(24).collect(), age, title, summary, link });
        if items.len() >= 30 { break; }
    }
    items
}

fn news_for(cat: &str) -> Vec<NewsItem> {
    let cat = match cat { "auto" | "markets" | "tech" | "macro" | "global" => cat, _ => "business" };
    let cache = NEWS_CACHE.get_or_init(|| Mutex::new(HashMap::new()));
    {
        let g = cache.lock().unwrap();
        if let Some((t, v)) = g.get(cat) {
            if now_epoch() - *t < 300 && !v.is_empty() { return v.clone(); }
        }
    }
    let mut all: Vec<NewsItem> = Vec::new();
    for (src, url) in news_feeds(cat) {
        if let Some(txt) = curl(url, 10) {
            let mut got = parse_rss(&txt, src);
            for it in got.drain(..) {
                if !all.iter().any(|x| x.title == it.title) { all.push(it); }
                if all.len() >= 24 { break; }
            }
        }
        if all.len() >= 12 { break; }
    }
    if all.is_empty() {
        // disk fallback
        let fname = format!("news-{}.tsv", cat);
        if let Some(c) = cache_read(&fname) {
            for line in c.lines() {
                let f: Vec<&str> = line.split('\t').collect();
                if f.len() >= 6 && f[0] == "item" {
                    all.push(NewsItem { source: f[1].into(), age: f[2].into(), title: f[3].into(), summary: f[4].into(), link: f[5].into() });
                }
            }
        }
    } else {
        let mut out = String::new();
        for it in &all { out.push_str(&format!("item\t{}\t{}\t{}\t{}\t{}\n", it.source, it.age, it.title, it.summary, it.link)); }
        cache_write(&format!("news-{}.tsv", cat), &out);
    }
    cache.lock().unwrap().insert(cat.to_string(), (now_epoch(), all.clone()));
    all
}

// ------------------------------------------------------------------ radar (/radar)
static RADAR_CACHE: OnceLock<Mutex<Option<(i64, String)>>> = OnceLock::new();

fn haversine_km(lat1: f64, lon1: f64, lat2: f64, lon2: f64) -> f64 {
    let r = 6371.0;
    let (p1, p2) = (lat1.to_radians(), lat2.to_radians());
    let dp = (lat2 - lat1).to_radians();
    let dl = (lon2 - lon1).to_radians();
    let a = (dp / 2.0).sin().powi(2) + p1.cos() * p2.cos() * (dl / 2.0).sin().powi(2);
    2.0 * r * a.sqrt().asin()
}

fn bearing_deg(lat1: f64, lon1: f64, lat2: f64, lon2: f64) -> f64 {
    let (p1, p2) = (lat1.to_radians(), lat2.to_radians());
    let dl = (lon2 - lon1).to_radians();
    let y = dl.sin() * p2.cos();
    let x = p1.cos() * p2.sin() - p1.sin() * p2.cos() * dl.cos();
    (y.atan2(x).to_degrees() + 360.0) % 360.0
}

#[derive(Clone)]
struct AcRow {
    callsign: String, lat: f64, lon: f64, alt: f64, spd: f64, track: f64,
    dist: f64, brg: f64, typ: String, squawk: String, vs: f64,
    ocode: String, dcode: String, ocity: String, dcity: String, prog: i32,
}

static ROUTE_CACHE: OnceLock<Mutex<HashMap<String, (i64, String, String, String, String, f64, f64, f64, f64)>>> = OnceLock::new();
static ROUTE_DISK: OnceLock<Mutex<()>> = OnceLock::new();

/// Origin/destination lookup via adsbdb.com (cached in memory + routes.tsv).
fn route_lookup(callsign: &str) -> (String, String, String, String, f64, f64, f64, f64) {
    let cache = ROUTE_CACHE.get_or_init(|| Mutex::new(HashMap::new()));
    {
        let g = cache.lock().unwrap();
        if let Some((t, o, d, oc, dc, olat, olon, dlat, dlon)) = g.get(callsign) {
            if now_epoch() - *t < 6 * 3600 {
                return (o.clone(), d.clone(), oc.clone(), dc.clone(), *olat, *olon, *dlat, *dlon);
            }
        }
    }
    let fname = "routes.tsv";
    let disk_lock = ROUTE_DISK.get_or_init(|| Mutex::new(()));
    {
        let _dl = disk_lock.lock().unwrap();
        if let Some(c) = cache_read(fname) {
            for line in c.lines() {
                let f: Vec<&str> = line.split('\t').collect();
                if f.len() >= 9 && f[0] == callsign {
                    let olat: f64 = f[5].parse().unwrap_or(0.0);
                    let olon: f64 = f[6].parse().unwrap_or(0.0);
                    let dlat: f64 = f[7].parse().unwrap_or(0.0);
                    let dlon: f64 = f[8].parse().unwrap_or(0.0);
                    let r = (f[1].to_string(), f[2].to_string(), f[3].to_string(), f[4].to_string(), olat, olon, dlat, dlon);
                    cache.lock().unwrap().insert(callsign.to_string(), (now_epoch(), r.0.clone(), r.1.clone(), r.2.clone(), r.3.clone(), olat, olon, dlat, dlon));
                    return r;
                }
            }
        }
    }
    let mut out = (String::new(), String::new(), String::new(), String::new(), 0.0, 0.0, 0.0, 0.0);
    let url = format!("https://api.adsbdb.com/v0/callsign/{}", urlenc(callsign));
    if let Some(txt) = curl(&url, 3) {
        if let Some(j) = parse_json(&txt) {
            if let Some(fr) = j.get("response").and_then(|v| v.get("flightroute")) {
                if let Some(o) = fr.get("origin") {
                    out.0 = o.get("iata_code").and_then(|v| v.s()).filter(|s| !s.is_empty())
                        .or_else(|| o.get("icao_code").and_then(|v| v.s())).unwrap_or("").to_string();
                    out.2 = o.get("municipality").and_then(|v| v.s()).unwrap_or("").to_string();
                    out.4 = o.get("latitude").and_then(|v| v.f()).unwrap_or(0.0);
                    out.5 = o.get("longitude").and_then(|v| v.f()).unwrap_or(0.0);
                    out.4 = o.get("latitude").and_then(|v| v.f()).unwrap_or(0.0);
                    out.5 = o.get("longitude").and_then(|v| v.f()).unwrap_or(0.0);
                }
                if let Some(d) = fr.get("destination") {
                    out.1 = d.get("iata_code").and_then(|v| v.s()).filter(|s| !s.is_empty())
                        .or_else(|| d.get("icao_code").and_then(|v| v.s())).unwrap_or("").to_string();
                    out.3 = d.get("municipality").and_then(|v| v.s()).unwrap_or("").to_string();
                    out.6 = d.get("latitude").and_then(|v| v.f()).unwrap_or(0.0);
                    out.7 = d.get("longitude").and_then(|v| v.f()).unwrap_or(0.0);
                    out.6 = d.get("latitude").and_then(|v| v.f()).unwrap_or(0.0);
                    out.7 = d.get("longitude").and_then(|v| v.f()).unwrap_or(0.0);
                }
            }
        }
    }
    cache.lock().unwrap().insert(callsign.to_string(), (now_epoch(), out.0.clone(), out.1.clone(), out.2.clone(), out.3.clone(), out.4, out.5, out.6, out.7));
    {
        let _dl = disk_lock.lock().unwrap();
        let mut existing = cache_read(fname).unwrap_or_default();
        existing.push_str(&format!("{}\t{}\t{}\t{}\t{}\t{:.4}\t{:.4}\t{:.4}\t{:.4}\n",
            callsign, out.0, out.1, out.2, out.3, out.4, out.5, out.6, out.7));
        cache_write(fname, &existing);
    }
    out
}

fn radar_tsv(cfg: &Config) -> String {
    let cache = RADAR_CACHE.get_or_init(|| Mutex::new(None));
    {
        let g = cache.lock().unwrap();
        if let Some((t, v)) = &*g {
            if now_epoch() - *t < 20 { return v.clone(); }
        }
    }
    let (clat, clon) = (cfg.lat, cfg.lon);
    let mut rows: Vec<AcRow> = Vec::new();
    // primary: adsb.lol
    let url = format!("https://api.adsb.lol/v2/lat/{:.4}/lon/{:.4}/dist/50", clat, clon);
    if let Some(txt) = curl(&url, 10) {
        if let Some(j) = parse_json(&txt) {
            if let Some(arr) = j.get("ac").and_then(|v| v.arr()) {
                for a in arr {
                    let Some(lat) = a.get("lat").and_then(|v| v.f()) else { continue };
                    let Some(lon) = a.get("lon").and_then(|v| v.f()) else { continue };
                    let callsign = a.get("flight").and_then(|v| v.s()).unwrap_or("").trim().to_string();
                    if callsign.is_empty() { continue; }
                    let alt = a.get("alt_baro").and_then(|v| v.f()).unwrap_or_else(|| a.get("alt_geom").and_then(|v| v.f()).unwrap_or(0.0));
                    let spd = a.get("gs").and_then(|v| v.f()).unwrap_or(0.0);
                    let track = a.get("track").and_then(|v| v.f()).unwrap_or(0.0);
                    let typ = a.get("t").and_then(|v| v.s()).unwrap_or("").to_string();
                    let squawk = a.get("squawk").and_then(|v| v.s()).unwrap_or("").to_string();
                    let vs = a.get("baro_rate").and_then(|v| v.f()).unwrap_or(0.0);
                    let dist = haversine_km(clat, clon, lat, lon);
                    let brg = bearing_deg(clat, clon, lat, lon);
                    rows.push(AcRow { callsign, lat, lon, alt, spd, track, dist, brg, typ, squawk, vs,
                        ocode: String::new(), dcode: String::new(), ocity: String::new(), dcity: String::new(), prog: -1 });
                }
            }
        }
    }
    // fallback: OpenSky
    if rows.is_empty() {
        let url = format!("https://opensky-network.org/api/states/all?lamin={:.4}&lomin={:.4}&lamax={:.4}&lomax={:.4}", clat - 0.6, clon - 0.6, clat + 0.6, clon + 0.6);
        if let Some(txt) = curl(&url, 10) {
            if let Some(j) = parse_json(&txt) {
                if let Some(arr) = j.get("states").and_then(|v| v.arr()) {
                    for s in arr {
                        let Some(st) = s.arr() else { continue };
                        let callsign = st.get(1).and_then(|v| v.s()).unwrap_or("").trim().to_string();
                        let Some(lon) = st.get(5).and_then(|v| v.f()) else { continue };
                        let Some(lat) = st.get(6).and_then(|v| v.f()) else { continue };
                        if callsign.is_empty() { continue; }
                        let alt_m = st.get(7).and_then(|v| v.f()).unwrap_or_else(|| st.get(13).and_then(|v| v.f()).unwrap_or(0.0));
                        let spd_ms = st.get(9).and_then(|v| v.f()).unwrap_or(0.0);
                        let track = st.get(10).and_then(|v| v.f()).unwrap_or(0.0);
                        let vs_ms = st.get(11).and_then(|v| v.f()).unwrap_or(0.0);
                        let squawk = st.get(14).and_then(|v| v.s()).unwrap_or("").to_string();
                        let dist = haversine_km(clat, clon, lat, lon);
                        let brg = bearing_deg(clat, clon, lat, lon);
                        rows.push(AcRow { callsign, lat, lon, alt: alt_m * 3.28084, spd: spd_ms * 1.94384, track, dist, brg,
                            typ: String::new(), squawk, vs: vs_ms * 196.85,
                            ocode: String::new(), dcode: String::new(), ocity: String::new(), dcity: String::new(), prog: -1 });
                    }
                }
            }
        }
    }
    let mut body = String::new();
    if !rows.is_empty() {
        rows.sort_by(|a, b| a.dist.partial_cmp(&b.dist).unwrap_or(std::cmp::Ordering::Equal));
        rows.truncate(40);
        // route lookups in parallel for the 16 nearest (adsbdb, 3s timeout, cached)
        let handles: Vec<_> = rows.iter().take(16).map(|r| {
            let cs = r.callsign.clone();
            std::thread::spawn(move || { let r = route_lookup(&cs); (cs, r) })
        }).collect();
        let mut routes: HashMap<String, (String, String, String, String, f64, f64, f64, f64)> = HashMap::new();
        for h in handles {
            if let Ok((cs, r)) = h.join() { routes.insert(cs, r); }
        }
        for r in &mut rows {
            if let Some((o, d, oc, dc, olat, olon, dlat, dlon)) = routes.get(&r.callsign) {
                r.ocode = o.clone(); r.dcode = d.clone(); r.ocity = oc.clone(); r.dcity = dc.clone();
                if (*olat != 0.0 || *olon != 0.0) && (*dlat != 0.0 || *dlon != 0.0) {
                    let do_km = haversine_km(*olat, *olon, r.lat, r.lon);
                    let dd_km = haversine_km(r.lat, r.lon, *dlat, *dlon);
                    if do_km + dd_km > 1.0 {
                        r.prog = ((do_km / (do_km + dd_km)) * 100.0).round().clamp(0.0, 100.0) as i32;
                    }
                }
            }
        }
        for r in &rows {
            body.push_str(&format!("ac\t{}\t{:.5}\t{:.5}\t{:.0}\t{:.0}\t{:.0}\t{:.1}\t{:.0}\t{}\t{}\t{:.0}\t{}\t{}\t{}\t{}\t{}\n",
                r.callsign, r.lat, r.lon, r.alt, r.spd, r.track, r.dist, r.brg, r.typ, r.squawk, r.vs, r.ocode, r.dcode, r.ocity, r.dcity, r.prog));
        }
        body.push_str(&format!("updated\t{}\n", now_epoch()));
        cache_write("radar.tsv", &body);
    } else if let Some(c) = cache_read("radar.tsv") {
        body = c;
    }
    *cache.lock().unwrap() = Some((now_epoch(), body.clone()));
    body
}

// ------------------------------------------------------------------ /state TSV
fn build_state(st: &State, cfg: &Config, bridge: &WinBridge, teams: &TeamsHub) -> String {
    let now = now_epoch();
    let tz_off = if st.tz_offset_secs != 0 { st.tz_offset_secs } else { cfg.tz_offset_secs };
    let (wd, _, m, d, _, _, _) = local_parts(now, tz_off);
    let imperial = cfg.units.starts_with("imp");
    let mut o = String::with_capacity(3072);
    o.push_str(&format!("clock\t{}\t{}, {} {}\t{}\n", clock_string(now, cfg.clock24, tz_off), DAYS[wd], d, MONTHS[(m - 1) as usize], cfg.place));
    o.push_str(&format!("cfg\t{}\t{}\t{}\t{}\t{}\n", if imperial { "mph" } else { "km/h" }, if cfg.clock24 { 1 } else { 0 }, cfg.forecast_days, cfg.units, cfg.orientation));
    if st.has_weather {
        o.push_str(&format!("weather\t{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}\n", st.temp, st.feels, st.hum, st.wind, st.is_day, st.cond, st.desc, st.sunrise, st.sunset));
        o.push_str(&format!("wxtra\t{}\t{}\t{}\n", st.uv_idx, st.wind_dir, st.wind_gust));
        for dy in &st.days { o.push_str(&format!("day\t{}\t{}\t{}\t{}\t{}\n", dy.label, dy.cond, dy.lo, dy.hi, dy.rain)); }
        for hr in &st.hours { o.push_str(&format!("hour\t{}\t{}\t{}\t{}\n", hr.label, hr.cond, hr.temp, hr.rain)); }
    }
    if st.has_air { o.push_str(&format!("air\t{}\t{}\n", st.pm25, st.air_desc)); }
    if !st.mkt_state.is_empty() { o.push_str(&format!("mkt\t{}\n", st.mkt_state)); }
    for s in &st.idx {
        let sp: Vec<String> = s.spark.iter().map(|v| v.to_string()).collect();
        o.push_str(&format!("idx\t{}\t{:.2}\t{:.2}\t{}\t{}\n", s.name, s.value, s.pct, sp.join(","), s.sym));
    }
    for s in &st.stk {
        let sp: Vec<String> = s.spark.iter().map(|v| v.to_string()).collect();
        o.push_str(&format!("stk\t{}\t{:.2}\t{:.2}\t{}\t{}\n", s.name, s.value, s.pct, sp.join(","), s.sym));
    }
    for s in &st.win { o.push_str(&stock_line("win", s)); }
    for s in &st.lose { o.push_str(&stock_line("lose", s)); }
    let mut cal_count = 0usize;
    if cfg.teams_enabled {
        let tg = teams.state.lock().unwrap();
        for mt in &tg.meetings {
            if cal_count >= 8 { break; }
            o.push_str(&format!("cal\t{}\t{}\n", mt.time, mt.title));
            cal_count += 1;
        }
    }
    for c in &st.cal {
        if cal_count >= 8 { break; }
        o.push_str(&format!("cal\t{}\t{}\n", c.time, c.title));
        cal_count += 1;
    }
    let pc = &st.pc;
    let gname = if pc.gpu_name.is_empty() { "—" } else { &pc.gpu_name };
    let cname = if !pc.cpu_name.is_empty() { &pc.cpu_name } else if !cfg.cpu_name.is_empty() { &cfg.cpu_name } else { "—" };
    let cc = if pc.cpu_cores > 0 { pc.cpu_cores } else { cfg.cpu_cores };
    let ct = if pc.cpu_threads > 0 { pc.cpu_threads } else { cfg.cpu_threads };
    o.push_str(&format!("gpu\t{}\t{}\t{}\t{:.1}\t{:.0}\t{}\t{}\t{}\n", gname, pc.gpu_temp, pc.gpu_load, pc.gpu_mem_used, pc.gpu_mem_total, pc.gpu_power, pc.gpu_clock, pc.gpu_fan));
    o.push_str(&format!("cpu\t{}\t{}\t{}\t{}\t{}\n", cname, pc.cpu_load, pc.cpu_temp, cc, ct));
    o.push_str(&format!("ram\t{:.1}\t{:.1}\t{}\n", pc.ram_used, pc.ram_total, pc.ram_pct));
    o.push_str(&format!("fps\t{}\t{}\t{:.0}\t{:.1}\n", pc.fps, pc.fps_low, pc.latency, pc.frame_ms));
    o.push_str(&format!("misc\t{}\t{}\t{}\t{}\n", pc.battery, pc.ac, pc.disk_pct, pc.uptime));
    o.push_str(&format!("net\t{:.1}\t{:.1}\t{}\n", pc.net_rx_mbps, pc.net_tx_mbps, pc.top_proc));
    o.push_str(&format!("hw\t{}\t{}\t{:.0}\t{:.0}\t{}\t{}\n",
        if pc.ram_spec.is_empty() { "RAM" } else { &pc.ram_spec },
        if pc.pc_model.is_empty() { "Windows PC" } else { &pc.pc_model },
        pc.disk_used_gb, pc.disk_total_gb, pc.wifi_ssid, pc.wifi_mbps));
    {
        let lv = bridge.live.lock().unwrap();
        o.push_str(&format!("br\t{}\n", lv.brightness));
        o.push_str(&format!("pwr\t{}\n", lv.power_plan));
        o.push_str(&format!("aud\t{}\n", lv.audio_dev));
        o.push_str(&format!("lock\t{}\n", if lv.locked { 1 } else { 0 }));
        o.push_str(&format!("mic\t{}\t{}\n", if lv.media.mic_muted { 1 } else { 0 }, if lv.media.spk_muted { 1 } else { 0 }));
        o.push_str(&format!("ncnt\t{}\n", lv.notifs.len()));
        if lv.call.active {
            o.push_str(&format!("call\t{}\t{}\t{}\t{}\n", lv.call.id, lv.call.app, lv.call.caller, lv.call.status));
        } else {
            o.push_str("call\t\n");
        }
    }
    o.push_str(&format!("job\t{}\n", if !st.job_banner.is_empty() && now < st.job_done_until { st.job_banner.as_str() } else { "" }));
    o.push_str(&format!("updated\t{}\n", now));
    o
}

fn build_pc_tsv(st: &State, cfg: &Config, bridge: &WinBridge) -> String {
    let now = now_epoch();
    let tz_off = if st.tz_offset_secs != 0 { st.tz_offset_secs } else { cfg.tz_offset_secs };
    let (wd, _, m, d, _, _, _) = local_parts(now, tz_off);
    let mut o = String::with_capacity(384);
    o.push_str(&format!("clock\t{}\t{}, {} {}\t{}\n", clock_string(now, cfg.clock24, tz_off), DAYS[wd], d, MONTHS[(m - 1) as usize], cfg.place));
    let pc = &st.pc;
    let gname = if pc.gpu_name.is_empty() { "—" } else { &pc.gpu_name };
    let cname = if !pc.cpu_name.is_empty() { &pc.cpu_name } else if !cfg.cpu_name.is_empty() { &cfg.cpu_name } else { "—" };
    let cc = if pc.cpu_cores > 0 { pc.cpu_cores } else { cfg.cpu_cores };
    let ct = if pc.cpu_threads > 0 { pc.cpu_threads } else { cfg.cpu_threads };
    o.push_str(&format!("gpu\t{}\t{}\t{}\t{:.1}\t{:.0}\t{}\t{}\t{}\n", gname, pc.gpu_temp, pc.gpu_load, pc.gpu_mem_used, pc.gpu_mem_total, pc.gpu_power, pc.gpu_clock, pc.gpu_fan));
    o.push_str(&format!("cpu\t{}\t{}\t{}\t{}\t{}\n", cname, pc.cpu_load, pc.cpu_temp, cc, ct));
    o.push_str(&format!("ram\t{:.1}\t{:.1}\t{}\n", pc.ram_used, pc.ram_total, pc.ram_pct));
    o.push_str(&format!("fps\t{}\t{}\t{:.0}\t{:.1}\n", pc.fps, pc.fps_low, pc.latency, pc.frame_ms));
    o.push_str(&format!("misc\t{}\t{}\t{}\t{}\n", pc.battery, pc.ac, pc.disk_pct, pc.uptime));
    o.push_str(&format!("net\t{:.1}\t{:.1}\t{}\n", pc.net_rx_mbps, pc.net_tx_mbps, pc.top_proc));
    o.push_str(&format!("hw\t{}\t{}\t{:.0}\t{:.0}\t{}\t{}\n",
        if pc.ram_spec.is_empty() { "RAM" } else { &pc.ram_spec },
        if pc.pc_model.is_empty() { "Windows PC" } else { &pc.pc_model },
        pc.disk_used_gb, pc.disk_total_gb, pc.wifi_ssid, pc.wifi_mbps));
    {
        let lv = bridge.live.lock().unwrap();
        o.push_str(&format!("br\t{}\n", lv.brightness));
        o.push_str(&format!("pwr\t{}\n", lv.power_plan));
        o.push_str(&format!("aud\t{}\n", lv.audio_dev));
        o.push_str(&format!("lock\t{}\n", if lv.locked { 1 } else { 0 }));
        o.push_str(&format!("mic\t{}\t{}\n", if lv.media.mic_muted { 1 } else { 0 }, if lv.media.spk_muted { 1 } else { 0 }));
        o.push_str(&format!("ncnt\t{}\n", lv.notifs.len()));
        if lv.call.active {
            o.push_str(&format!("call\t{}\t{}\t{}\t{}\n", lv.call.id, lv.call.app, lv.call.caller, lv.call.status));
        } else {
            o.push_str("call\t\n");
        }
    }
    o.push_str(&format!("job\t{}\n", if !st.job_banner.is_empty() && now < st.job_done_until { st.job_banner.as_str() } else { "" }));
    o.push_str(&format!("updated\t{}\n", now));
    o
}

fn respond_bytes_etag(s: &mut TcpStream, code: u16, ctype: &str, body: &[u8], etag: Option<&str>) {
    let reason = match code { 200 => "OK", 304 => "Not Modified", 400 => "Bad Request", 403 => "Forbidden", 404 => "Not Found", 502 => "Bad Gateway", _ => "Error" };
    let etag_hdr = match etag { Some(e) => format!("ETag: {}\r\n", e), None => String::new() };
    let h = format!("HTTP/1.0 {} {}\r\nContent-Type: {}\r\nContent-Length: {}\r\n{}Cache-Control: no-store\r\nConnection: close\r\n\r\n", code, reason, ctype, if code == 304 { 0 } else { body.len() }, etag_hdr);
    let _ = s.write_all(h.as_bytes());
    if code != 304 { let _ = s.write_all(body); }
}

fn respond_bytes(s: &mut TcpStream, code: u16, ctype: &str, body: &[u8]) {
    respond_bytes_etag(s, code, ctype, body, None);
}

fn respond_tsv_etag(s: &mut TcpStream, body: &str, inm: Option<&str>) {
    let tag = fnv1a_etag(body.as_bytes());
    if inm == Some(tag.as_str()) {
        respond_bytes_etag(s, 304, "text/tab-separated-values; charset=utf-8", b"", Some(&tag));
    } else {
        respond_bytes_etag(s, 200, "text/tab-separated-values; charset=utf-8", body.as_bytes(), Some(&tag));
    }
}

fn respond(s: &mut TcpStream, code: u16, ctype: &str, body: &str) {
    respond_bytes(s, code, ctype, body.as_bytes());
}

fn handle_client(mut s: TcpStream, st: Arc<Mutex<State>>, cfgs: Arc<Mutex<Config>>, bridge: Arc<WinBridge>, teams: Arc<TeamsHub>) {
    let _ = s.set_read_timeout(Some(Duration::from_secs(2)));
    let mut buf = [0u8; 4096];
    let n = match s.read(&mut buf) { Ok(n) if n > 0 => n, _ => return };
    let req = String::from_utf8_lossy(&buf[..n]).to_string();
    let first = req.lines().next().unwrap_or("");
    let mut parts = first.split_whitespace();
    let method = parts.next().unwrap_or("");
    let target = parts.next().unwrap_or("/");
    let (path, query_raw) = target.split_once('?').unwrap_or((target, ""));
    let mut query = HashMap::new();
    for kv in query_raw.split('&') {
        if let Some((k, v)) = kv.split_once('=') { query.insert(urldecode(k), urldecode(v)); }
    }
    if path == "/health" { respond(&mut s, 200, "text/plain", "ok\n"); return; }
    let cfg = cfgs.lock().unwrap().clone();
    let token_given = req.lines().any(|l| {
        let mut kv = l.splitn(2, ':');
        let k = kv.next().unwrap_or("").trim();
        let v = kv.next().unwrap_or("").trim();
        k.eq_ignore_ascii_case("x-kt3-token") && v == cfg.token
    });
    if !cfg.token.is_empty() && !token_given { respond(&mut s, 403, "text/plain", "forbidden\n"); return; }
    LAST_CLIENT_EPOCH.store(now_epoch(), Ordering::Relaxed);
    let inm = req.lines().find_map(|l| {
        let mut kv = l.splitn(2, ':');
        let k = kv.next().unwrap_or("").trim();
        let v = kv.next().unwrap_or("").trim();
        if k.eq_ignore_ascii_case("if-none-match") { Some(v.to_string()) } else { None }
    });
    if method == "GET" && path == "/state" {
        if query.get("view").map(|v| v == "pc").unwrap_or(false) {
            LAST_PC_VIEW_EPOCH.store(now_epoch(), Ordering::Relaxed);
        }
        let body = { let g = st.lock().unwrap(); build_state(&g, &cfg, &bridge, &teams) };
        respond_tsv_etag(&mut s, &body, inm.as_deref());
    } else if method == "GET" && path == "/pc" {
        LAST_PC_VIEW_EPOCH.store(now_epoch(), Ordering::Relaxed);
        let body = { let g = st.lock().unwrap(); build_pc_tsv(&g, &cfg, &bridge) };
        respond_tsv_etag(&mut s, &body, inm.as_deref());
    } else if method == "GET" && path == "/now" {
        if !cfg.media { respond(&mut s, 200, "text/tab-separated-values; charset=utf-8", "state\tstopped\n"); return; }
        let since: i64 = query.get("since").and_then(|v| v.parse().ok()).unwrap_or(-1);
        let lv = bridge.live.lock().unwrap().clone();
        let m = &lv.media;
        let now_ms = SystemTime::now().duration_since(UNIX_EPOCH).map(|d| d.as_millis() as i64).unwrap_or(0);
        let mut live_pos = m.pos;
        if m.state == "playing" && m.sample_epoch_ms > 0 {
            live_pos += ((now_ms - m.sample_epoch_ms) / 1000).max(0) as i32;
            if m.dur > 0 && live_pos > m.dur { live_pos = m.dur; }
        }
        let mut out = String::new();
        if since == m.rev && m.rev > 0 {
            out.push_str("same\n");
        } else {
            out.push_str(&format!(
                "rev\t{}\nstate\t{}\ntitle\t{}\nartist\t{}\nalbum\t{}\napp\t{}\npos\t{}\ndur\t{}\nvol\t{}\n",
                m.rev, if m.state.is_empty() { "stopped" } else { &m.state },
                m.title, m.artist, m.album, m.app, live_pos, m.dur, m.vol
            ));
            if !m.art_id.is_empty() && m.art_rev > 0 {
                out.push_str(&format!("art\t{}\t{}\n", m.art_id, m.art_rev));
            } else {
                out.push_str("art\t\t0\n");
            }
        }
        out.push_str(&format!("mic\t{}\t{}\n", if m.mic_muted { 1 } else { 0 }, if m.spk_muted { 1 } else { 0 }));
        if lv.call.active {
            out.push_str(&format!("call\t{}\t{}\t{}\t{}\n", lv.call.id, lv.call.app, lv.call.caller, lv.call.status));
        } else {
            out.push_str("call\t\n");
        }
        respond(&mut s, 200, "text/tab-separated-values; charset=utf-8", &out);
    } else if method == "GET" && path.starts_with("/art/") {
        let want_rgb = query.get("fmt").map(|v| v == "rgb565").unwrap_or(false);
        if want_rgb {
            let bytes = bridge.live.lock().unwrap().media.art_rgb96.clone();
            if bytes.len() == 96 * 96 * 2 {
                respond_bytes(&mut s, 200, "application/octet-stream", &bytes);
            } else {
                respond(&mut s, 404, "text/plain", "no art\n");
            }
        } else {
            let bytes = bridge.live.lock().unwrap().media.art_bytes.clone();
            if bytes.len() == 38 * 300 {
                respond_bytes(&mut s, 200, "application/octet-stream", &bytes);
            } else {
                respond(&mut s, 404, "text/plain", "no art\n");
            }
        }
    } else if method == "POST" && path.starts_with("/action/") {
        let act = path.trim_start_matches("/action/");
        match act {
            "playpause" | "next" | "previous" | "mute" => { bridge.send(&format!("MEDIA|{}", act)); }
            "seek" => {
                let pos: i32 = query.get("pos").and_then(|v| v.parse().ok()).unwrap_or(0).max(0);
                bridge.send(&format!("MEDIA|seek|{}", pos));
                bridge.live.lock().unwrap().media.pos = pos;
            }
            "volume" => {
                let lvl: i32 = query.get("level").and_then(|v| v.parse().ok()).unwrap_or(50).clamp(0, 100);
                bridge.send(&format!("MEDIA|volume|{}", lvl));
                bridge.live.lock().unwrap().media.vol = lvl;
            }
            _ => { respond(&mut s, 400, "text/plain", "unknown action\n"); return; }
        }
        respond(&mut s, 200, "text/plain", "ok\n");
    } else if method == "GET" && path == "/comms" {
        let lv = bridge.live.lock().unwrap().clone();
        let tg = teams.state.lock().unwrap().clone();
        let stg = st.lock().unwrap().clone();
        let mut out = String::with_capacity(2048);
        out.push_str(&format!("teams_conn\t{}\t{}\t{}\n", if tg.connected { 1 } else { 0 }, tg.account, tg.last_error));
        out.push_str(&format!("deck\t{}\t{}\n", if lv.media.mic_muted { 1 } else { 0 }, if lv.media.spk_muted { 1 } else { 0 }));
        let mut mcnt = 0usize;
        if cfg.teams_enabled {
            for m in &tg.meetings {
                if mcnt >= 10 { break; }
                out.push_str(&format!("meet\t{}\t{}\t{}\n", m.time, m.title, if m.online { 1 } else { 0 }));
                mcnt += 1;
            }
        }
        for c in &stg.cal {
            if mcnt >= 10 { break; }
            out.push_str(&format!("meet\t{}\t{}\t0\n", c.time, c.title));
            mcnt += 1;
        }
        for t in tg.tasks.iter().take(12) {
            out.push_str(&format!("task\t{}\t{}\t{}\t{}\n", t.kind, t.title, t.due, t.status));
        }
        for n in lv.notifs.iter().take(12) {
            out.push_str(&format!("notif\t{}\t{}\t{}\t{}\t{}\t{}\n", n.id, n.app, n.title, n.body, n.age, if n.is_call { 1 } else { 0 }));
        }
        if lv.call.active {
            out.push_str(&format!("call\t{}\t{}\t{}\t{}\n", lv.call.id, lv.call.app, lv.call.caller, lv.call.status));
        }
        respond(&mut s, 200, "text/tab-separated-values; charset=utf-8", &out);
    } else if method == "GET" && path == "/clip" {
        let clips = bridge.live.lock().unwrap().clips.clone();
        let mut out = format!("n\t{}\n", clips.len());
        for (i, c) in clips.iter().enumerate() { out.push_str(&format!("clip\t{}\t{}\n", i, c.replace(['\t', '\r', '\n'], " "))); }
        respond(&mut s, 200, "text/tab-separated-values; charset=utf-8", &out);
    } else if method == "GET" && path == "/pin" {
        respond(&mut s, 200, "text/tab-separated-values; charset=utf-8", &pin_tsv());
    } else if method == "GET" && path == "/pin/art" {
        let b = pin_art();
        if b.len() == PIN_BYTES { respond_bytes(&mut s, 200, "application/octet-stream", &b); }
        else { respond(&mut s, 404, "text/plain", "no art\n"); }
    } else if method == "POST" && path.starts_with("/call/") {
        let act = path.trim_start_matches("/call/");
        let id: String = query.get("id").cloned().unwrap_or_default()
            .chars().filter(|c| c.is_ascii_alphanumeric() || *c == '_' || *c == '-').take(64).collect();
        match act {
            "accept" | "decline" | "hangup" => {
                bridge.send(&format!("CALL|{}|{}", act, id));
                bridge.live.lock().unwrap().call.active = false;
            }
            "mic_mute" => {
                bridge.send("CALL|mic_mute");
                let mut lv = bridge.live.lock().unwrap();
                lv.media.mic_muted = !lv.media.mic_muted;
            }
            _ => { respond(&mut s, 400, "text/plain", "unknown call act\n"); return; }
        }
        respond(&mut s, 200, "text/plain", "ok\n");
    } else if method == "POST" && path == "/notif/dismiss" {
        let id: String = query.get("id").cloned().unwrap_or_default()
            .chars().filter(|c| !matches!(c, '|' | '\r' | '\n' | '\0')).take(128).collect();
        if id == "all" {
            bridge.send("NOTIF|clear");
            bridge.live.lock().unwrap().notifs.clear();
        } else if !id.is_empty() {
            bridge.send(&format!("NOTIF|dismiss|{}", id));
            bridge.live.lock().unwrap().notifs.retain(|n| n.id != id);
        }
        respond(&mut s, 200, "text/plain", "ok\n");
    } else if method == "POST" && path.starts_with("/deck/") {
        let cmd = path.trim_start_matches("/deck/");
        match cmd {
            "mic_mute" => {
                bridge.send("DECK|mic_mute");
                let mut lv = bridge.live.lock().unwrap();
                lv.media.mic_muted = !lv.media.mic_muted;
            }
            "spk_mute" => {
                bridge.send("DECK|spk_mute");
                let mut lv = bridge.live.lock().unwrap();
                lv.media.spk_muted = !lv.media.spk_muted;
            }
            "lock" | "sleep_display" => { bridge.send(&format!("DECK|{}", cmd)); }
            "companion" => {
                let h = if cfg.ui_bind == "0.0.0.0" { "127.0.0.1" } else { &cfg.ui_bind };
                bridge.send(&format!("DECK|open_url|http://{}:{}/", h, cfg.ui_port));
            }
            "launch" => {
                let app: String = query.get("app").cloned().unwrap_or_default()
                    .chars().filter(|c| c.is_ascii_alphanumeric() || *c == '_' || *c == '-').take(32).collect();
                if !app.is_empty() { bridge.send(&format!("DECK|launch|{}", app)); }
            }
            "brightness" => {
                let lvl: i32 = query.get("level").and_then(|v| v.parse().ok()).unwrap_or(70).clamp(0, 100);
                bridge.send(&format!("DECK|brightness|{}", lvl));
                bridge.live.lock().unwrap().brightness = lvl;
            }
            "shortcut" => {
                let nm: String = query.get("name").cloned().unwrap_or_default()
                    .chars().filter(|c| c.is_ascii_alphanumeric() || *c == '_' || *c == '-').take(32).collect();
                if !nm.is_empty() { bridge.send(&format!("DECK|shortcut|{}", nm)); }
            }
            "power" => { bridge.send("DECK|power|next"); }
            "audio" => { bridge.send("DECK|audio|next"); }
            "focus" => {
                bridge.send("DECK|focus|next");
                let mut lv = bridge.live.lock().unwrap();
                lv.brightness = 25;
                lv.media.mic_muted = true;
            }
            "pin_clip" => { let _ = pin_from_clipboard(&bridge); }
            "job_clear" => {
                let mut g = st.lock().unwrap();
                g.job_banner.clear(); g.job_done_until = 0;
            }
            _ => { respond(&mut s, 400, "text/plain", "unknown deck cmd\n"); return; }
        }
        respond(&mut s, 200, "text/plain", "ok\n");
    } else if method == "GET" && path == "/news" {
        let cat = query.get("cat").cloned().unwrap_or_else(|| "business".into());
        let page: usize = query.get("page").and_then(|v| v.parse().ok()).unwrap_or(1).max(1);
        let size: usize = query.get("size").and_then(|v| v.parse().ok()).unwrap_or(12).clamp(1, 24);
        let items = news_for(&cat);
        let total = items.len();
        let start = (page - 1) * size;
        let mut out = format!("cat\t{}\ntotal\t{}\npage\t{}\nsize\t{}\n", cat, total, page, size);
        for it in items.iter().skip(start).take(size) {
            out.push_str(&format!("item\t{}\t{}\t{}\t{}\t{}\n", it.source, it.age, it.title, it.summary, it.link));
        }
        respond(&mut s, 200, "text/tab-separated-values; charset=utf-8", &out);
    } else if method == "GET" && path == "/radar" {
        let body = radar_tsv(&cfg);
        respond(&mut s, 200, "text/tab-separated-values; charset=utf-8", &body);
    } else if method == "GET" && path == "/stock" {
        let sym = query.get("sym").cloned().unwrap_or_default();
        let range = query.get("range").cloned().unwrap_or_else(|| "1d".into());
        if sym.is_empty() { respond(&mut s, 400, "text/plain", "missing sym\n"); return; }
        match fetch_stock_detail(&cfg, &sym, &range) {
            Some(body) => respond(&mut s, 200, "text/tab-separated-values; charset=utf-8", &body),
            None => respond(&mut s, 502, "text/plain", "no data\n"),
        }
    } else if (method == "GET" || method == "POST") && path == "/refresh" {
        if let Some(c) = RADAR_CACHE.get() { *c.lock().unwrap() = None; }
        if let Some(c) = DETAIL_CACHE.get() { c.lock().unwrap().clear(); }
        if let Some(c) = NEWS_CACHE.get() { c.lock().unwrap().clear(); }
        let mut local = { st.lock().unwrap().clone() };
        fetch_weather(&cfg, &mut local);
        fetch_stocks(&cfg, &mut local);
        fetch_calendar(&cfg, &mut local);
        {
            let mut g = st.lock().unwrap();
            g.has_weather = local.has_weather; g.temp = local.temp; g.feels = local.feels;
            g.hum = local.hum; g.wind = local.wind; g.is_day = local.is_day;
            g.uv_idx = local.uv_idx; g.wind_dir = local.wind_dir; g.wind_gust = local.wind_gust;
            if local.tz_offset_secs != 0 { g.tz_offset_secs = local.tz_offset_secs; }
            g.cond = local.cond; g.desc = local.desc; g.sunrise = local.sunrise; g.sunset = local.sunset;
            g.days = local.days; g.hours = local.hours; g.has_air = local.has_air; g.pm25 = local.pm25; g.air_desc = local.air_desc;
            g.idx = local.idx; g.stk = local.stk; g.win = local.win; g.lose = local.lose;
            if !local.mkt_state.is_empty() { g.mkt_state = local.mkt_state; }
            g.cal = local.cal; g.updated = now_epoch();
        }
        respond(&mut s, 200, "text/plain", "refreshed\n");
    } else {
        respond(&mut s, 404, "text/plain", "not found\n");
    }
}

// ------------------------------------------------------------------ companion web frontend loader
const FALLBACK_HTML: &str = include_str!("../frontend/index.html");
const FALLBACK_CSS: &str = include_str!("../frontend/styles.css");
const FALLBACK_JS: &str = include_str!("../frontend/app.js");

fn read_frontend_asset(name: &str, fallback: &str) -> String {
    let candidates = [
        std::path::PathBuf::from("frontend").join(name),
        std::path::PathBuf::from("pc-hub").join("frontend").join(name),
    ];
    for p in &candidates {
        if let Ok(s) = std::fs::read_to_string(p) {
            return s;
        }
    }
    if let Ok(exe) = std::env::current_exe() {
        if let Some(dir) = exe.parent() {
            for up in [dir.to_path_buf(), dir.join("..").join("..")] {
                let p = up.join("frontend").join(name);
                if let Ok(s) = std::fs::read_to_string(p) {
                    return s;
                }
            }
        }
    }
    fallback.to_string()
}

pub(crate) fn json_str(s: &str) -> String {
    let mut o = String::from("\"");
    for c in s.chars() {
        match c {
            '"' => o.push_str("\\\""), '\\' => o.push_str("\\\\"), '\n' => o.push_str("\\n"), '\r' => o.push_str("\\r"), '\t' => o.push_str("\\t"),
            c if (c as u32) < 32 => o.push_str(&format!("\\u{:04x}", c as u32)),
            c => o.push(c),
        }
    }
    o.push('"');
    o
}

fn config_json(c: &Config, st: &State) -> String {
    let stocks: Vec<String> = c.stocks.iter().map(|(s, l)| format!("[{},{}]", json_str(s), json_str(l))).collect();
    let ics: Vec<String> = c.ics.iter().map(|s| json_str(s)).collect();
    let now = now_epoch();
    let tz_off = if st.tz_offset_secs != 0 { st.tz_offset_secs } else { c.tz_offset_secs };
    let hw = if st.pc.cpu_name.is_empty() {
        "Probing Windows hardware…".to_string()
    } else {
        format!("{} · {} ({}c/{}t) · {} · {} · Wi-Fi {}",
            st.pc.pc_model, st.pc.cpu_name, st.pc.cpu_cores, st.pc.cpu_threads,
            st.pc.ram_spec, st.pc.gpu_name,
            if st.pc.wifi_ssid.is_empty() { "—" } else { &st.pc.wifi_ssid })
    };
    let status = vec![
        format!("clock {}", clock_string(now, c.clock24, tz_off)),
        format!("place {} ({})", c.place, if c.auto_location { "auto" } else { "manual" }),
        if st.has_weather { format!("weather {}° · {} · UV {}", st.temp, st.desc, st.uv_idx) } else { "weather —".into() },
        format!("stocks {} watch entries{}", c.stocks.len(), if st.mkt_state.is_empty() { "".into() } else { format!(" ({})", st.mkt_state) }),
        format!("updated {}", now),
    ];
    let status_j: Vec<String> = status.iter().map(|s| json_str(s)).collect();
    format!(
        "{{\"auto_location\":{},\"media\":{},\"teams_enabled\":{},\"ms_client_id\":{},\"ms_tenant\":{},\"lat\":{},\"lon\":{},\"place\":{},\"tz\":{},\"units\":{},\"clock24\":{},\"forecast_days\":{},\"bind\":{},\"port\":{},\"ui_bind\":{},\"ui_port\":{},\"token\":{},\"orientation\":{},\"stocks\":[{}],\"universe\":{},\"ics\":[{}],\"cpu_name\":{},\"cpu_cores\":{},\"cpu_threads\":{},\"lhm\":{},\"weather_refresh\":{},\"stocks_refresh\":{},\"cal_refresh\":{},\"hw\":{},\"status\":[{}]}}",
        if c.auto_location { "true" } else { "false" },
        if c.media { "true" } else { "false" },
        if c.teams_enabled { "true" } else { "false" },
        json_str(&c.ms_client_id), json_str(&c.ms_tenant),
        c.lat, c.lon, json_str(&c.place), json_str(&c.tz), json_str(&c.units), if c.clock24 { "true" } else { "false" }, c.forecast_days,
        json_str(&c.bind), c.port, json_str(&c.ui_bind), c.ui_port, json_str(&c.token), json_str(&c.orientation), stocks.join(","), json_str(&c.universe.join(",")), ics.join(","),
        json_str(&c.cpu_name), c.cpu_cores, c.cpu_threads, if c.lhm { "true" } else { "false" }, c.weather_refresh, c.stocks_refresh, c.cal_refresh,
        json_str(&hw), status_j.join(",")
    )
}

fn apply_config_json(cur: &Config, body: &str) -> Option<Config> {
    let j = parse_json(body)?;
    let mut c = cur.clone();
    if let Some(v) = j.get("auto_location") { c.auto_location = v.truthy(); }
    if let Some(v) = j.get("media") { c.media = v.truthy(); }
    if let Some(v) = j.get("teams_enabled") { c.teams_enabled = v.truthy(); }
    if let Some(v) = j.get("ms_client_id").and_then(|v| v.s()) { c.ms_client_id = v.trim().to_string(); }
    if let Some(v) = j.get("ms_tenant").and_then(|v| v.s()) { c.ms_tenant = v.trim().to_string(); }
    if let Some(v) = j.get("lat").and_then(|v| v.f()) { c.lat = v; }
    if let Some(v) = j.get("lon").and_then(|v| v.f()) { c.lon = v; }
    if let Some(v) = j.get("place").and_then(|v| v.s()) { c.place = v.trim().to_string(); }
    if let Some(v) = j.get("tz").and_then(|v| v.s()) { c.tz = v.trim().to_string(); }
    if let Some(v) = j.get("units").and_then(|v| v.s()) { c.units = v.to_string(); }
    if let Some(v) = j.get("clock24") { c.clock24 = v.truthy(); }
    if let Some(v) = j.get("forecast_days").and_then(|v| v.f()) { c.forecast_days = v.round() as i64; }
    if let Some(v) = j.get("bind").and_then(|v| v.s()) { c.bind = v.trim().to_string(); }
    if let Some(v) = j.get("port").and_then(|v| v.f()) { c.port = v.round() as u16; }
    if let Some(v) = j.get("ui_bind").and_then(|v| v.s()) { c.ui_bind = v.trim().to_string(); }
    if let Some(v) = j.get("ui_port").and_then(|v| v.f()) { c.ui_port = v.round() as u16; }
    if let Some(v) = j.get("token").and_then(|v| v.s()) {
        let t = v.trim().to_string();
        if !t.is_empty() { c.token = t; } // Never allow blanking auth token via UI POST
    }
    if let Some(v) = j.get("orientation").and_then(|v| v.s()) { c.orientation = v.trim().to_string(); }
    if let Some(v) = j.get("universe").and_then(|v| v.s()) {
        c.universe = v.split(',').map(|x| x.trim().to_string()).filter(|x| !x.is_empty()).collect();
    }
    if let Some(v) = j.get("cpu_name").and_then(|v| v.s()) { c.cpu_name = v.trim().to_string(); }
    if let Some(v) = j.get("cpu_cores").and_then(|v| v.f()) { c.cpu_cores = v.round() as i32; }
    if let Some(v) = j.get("cpu_threads").and_then(|v| v.f()) { c.cpu_threads = v.round() as i32; }
    if let Some(v) = j.get("lhm") { c.lhm = v.truthy(); }
    if let Some(v) = j.get("weather_refresh").and_then(|v| v.f()) { c.weather_refresh = v.round() as u64; }
    if let Some(v) = j.get("stocks_refresh").and_then(|v| v.f()) { c.stocks_refresh = v.round() as u64; }
    if let Some(v) = j.get("cal_refresh").and_then(|v| v.f()) { c.cal_refresh = v.round() as u64; }
    if let Some(arr) = j.get("stocks").and_then(|v| v.arr()) {
        let mut list = Vec::new();
        for it in arr {
            if list.len() >= MAX_STOCKS { break; }
            if let Some(a) = it.arr() {
                let sym = a.first().and_then(|v| v.s()).unwrap_or("").trim().to_string();
                let label = a.get(1).and_then(|v| v.s()).unwrap_or(&sym).trim().to_string();
                if !sym.is_empty() { list.push((sym, if label.is_empty() { "".into() } else { label })); }
            }
        }
        c.stocks = list;
    }
    if let Some(arr) = j.get("ics").and_then(|v| v.arr()) {
        c.ics = arr.iter().filter_map(|v| v.s()).map(|s| s.trim().to_string())
            .filter(|s| s.starts_with("https://") || s.starts_with("http://")).collect();
    }
    normalize_config(&mut c);
    Some(c)
}

fn handle_ui(mut s: TcpStream, cfgs: Arc<Mutex<Config>>, st: Arc<Mutex<State>>, teams: Arc<TeamsHub>) {
    let _ = s.set_read_timeout(Some(Duration::from_secs(3)));
    let mut buf: Vec<u8> = Vec::new();
    let mut tmp = [0u8; 4096];
    let mut head_end = None;
    while head_end.is_none() && buf.len() < 65536 {
        let n = match s.read(&mut tmp) { Ok(n) if n > 0 => n, _ => break };
        buf.extend_from_slice(&tmp[..n]);
        head_end = buf.windows(4).position(|w| w == b"\r\n\r\n").map(|p| p + 4);
    }
    let Some(he) = head_end else { return };
    let head = String::from_utf8_lossy(&buf[..he]).to_string();
    let mut lines = head.split("\r\n");
    let Some(first) = lines.next() else { return };
    let mut parts = first.split_whitespace();
    let method = parts.next().unwrap_or("");
    let target = parts.next().unwrap_or("/");
    let (path, qraw) = target.split_once('?').unwrap_or((target, ""));
    let mut query = HashMap::new();
    for kv in qraw.split('&') {
        if let Some((k, v)) = kv.split_once('=') { query.insert(urldecode(k), urldecode(v)); }
    }
    let mut clen: usize = 0;
    let mut host_hdr = String::new();
    let mut origin_hdr = String::new();
    for l in lines {
        if let Some((k, v)) = l.split_once(':') {
            let kl = k.trim();
            if kl.eq_ignore_ascii_case("content-length") { clen = v.trim().parse().unwrap_or(0); }
            else if kl.eq_ignore_ascii_case("host") { host_hdr = v.trim().to_ascii_lowercase(); }
            else if kl.eq_ignore_ascii_case("origin") { origin_hdr = v.trim().to_ascii_lowercase(); }
        }
    }
    if path.starts_with("/api/") {
        let h_ok = host_hdr.starts_with("127.0.0.1") || host_hdr.starts_with("localhost") || host_hdr.starts_with("[::1]");
        let o_ok = origin_hdr.is_empty() || origin_hdr.starts_with("http://127.0.0.1") || origin_hdr.starts_with("http://localhost");
        if !h_ok || (method == "POST" && !o_ok) {
            respond(&mut s, 403, "application/json", "{\"ok\":false,\"error\":\"forbidden\"}");
            return;
        }
    }
    let mut body = buf[he..].to_vec();
    while body.len() < clen && body.len() < 262144 {
        match s.read(&mut tmp) { Ok(n) if n > 0 => body.extend_from_slice(&tmp[..n]), _ => break }
    }
    body.truncate(clen.min(body.len()));
    let body = String::from_utf8_lossy(&body).to_string();

    match (method, path) {
        ("GET", "/") => {
            let body = read_frontend_asset("index.html", FALLBACK_HTML);
            respond(&mut s, 200, "text/html; charset=utf-8", &body);
        }
        ("GET", "/styles.css") => {
            let body = read_frontend_asset("styles.css", FALLBACK_CSS);
            respond(&mut s, 200, "text/css; charset=utf-8", &body);
        }
        ("GET", "/app.js") => {
            let body = read_frontend_asset("app.js", FALLBACK_JS);
            respond(&mut s, 200, "application/javascript; charset=utf-8", &body);
        }
        ("GET", "/api/config") => {
            let c = cfgs.lock().unwrap().clone();
            let g = st.lock().unwrap();
            respond(&mut s, 200, "application/json", &config_json(&c, &g));
        }
        ("POST", "/api/redetect") => {
            let mut c = cfgs.lock().unwrap().clone();
            c.auto_location = true;
            let ok = detect_location(&mut c);
            if ok {
                save_config(&c);
                *cfgs.lock().unwrap() = c.clone();
                if let Some(rc) = RADAR_CACHE.get() { *rc.lock().unwrap() = None; }
                let mut local = { st.lock().unwrap().clone() };
                fetch_weather(&c, &mut local);
                let mut g = st.lock().unwrap();
                g.has_weather = local.has_weather; g.temp = local.temp; g.feels = local.feels;
                g.hum = local.hum; g.wind = local.wind; g.is_day = local.is_day;
                g.uv_idx = local.uv_idx; g.wind_dir = local.wind_dir; g.wind_gust = local.wind_gust;
                if local.tz_offset_secs != 0 { g.tz_offset_secs = local.tz_offset_secs; }
                g.cond = local.cond; g.desc = local.desc; g.sunrise = local.sunrise; g.sunset = local.sunset;
                g.days = local.days; g.hours = local.hours; g.has_air = local.has_air; g.pm25 = local.pm25; g.air_desc = local.air_desc;
            }
            respond(&mut s, 200, "application/json", &format!("{{\"ok\":{},\"place\":{}}}", if ok { "true" } else { "false" }, json_str(&c.place)));
        }
        ("POST", "/api/config") => {
            let cur = cfgs.lock().unwrap().clone();
            match apply_config_json(&cur, &body) {
                Some(newc) => {
                    save_config(&newc);
                    *cfgs.lock().unwrap() = newc;
                    respond(&mut s, 200, "application/json", "{\"ok\":true}");
                }
                None => respond(&mut s, 400, "application/json", "{\"ok\":false,\"error\":\"bad json\"}"),
            }
        }
        ("GET", "/api/geo") => {
            let q = query.get("q").cloned().unwrap_or_default();
            let mut out = String::from("[");
            if !q.is_empty() {
                let url = format!("https://geocoding-api.open-meteo.com/v1/search?name={}&count=5&language=en&format=json", urlenc(&q));
                if let Some(txt) = curl(&url, 8) {
                    if let Some(j) = parse_json(&txt) {
                        if let Some(arr) = j.get("results").and_then(|v| v.arr()) {
                            let mut items = Vec::new();
                            for it in arr {
                                let name = it.get("name").and_then(|v| v.s()).unwrap_or("");
                                let admin = it.get("admin1").and_then(|v| v.s()).unwrap_or("");
                                let country = it.get("country").and_then(|v| v.s()).unwrap_or("");
                                let lat = it.get("latitude").and_then(|v| v.f()).unwrap_or(0.0);
                                let lon = it.get("longitude").and_then(|v| v.f()).unwrap_or(0.0);
                                let tz = it.get("timezone").and_then(|v| v.s()).unwrap_or("");
                                items.push(format!("{{\"name\":{},\"admin1\":{},\"country\":{},\"lat\":{},\"lon\":{},\"timezone\":{}}}", json_str(name), json_str(admin), json_str(country), lat, lon, json_str(tz)));
                            }
                            out.push_str(&items.join(","));
                        }
                    }
                }
            }
            out.push(']');
            respond(&mut s, 200, "application/json", &out);
        }
        ("GET", "/api/teams/status") => {
            let tg = teams.state.lock().unwrap().clone();
            let lg = teams.login.lock().unwrap().clone();
            let err = if !lg.error.is_empty() { lg.error } else { tg.last_error };
            let j = format!(
                "{{\"connected\":{},\"account\":{},\"pending\":{},\"user_code\":{},\"verification_uri\":{},\"error\":{},\"meetings\":{},\"tasks\":{}}}",
                if tg.connected { "true" } else { "false" },
                json_str(&tg.account),
                if lg.pending { "true" } else { "false" },
                json_str(&lg.user_code),
                json_str(&lg.verification_uri),
                json_str(&err),
                tg.meetings.len(), tg.tasks.len()
            );
            respond(&mut s, 200, "application/json", &j);
        }
        ("POST", "/api/teams/login") => {
            let c = cfgs.lock().unwrap().clone();
            let dl = teams.start_login(&c.ms_client_id, &c.ms_tenant, c.tz_offset_secs);
            let j = format!(
                "{{\"user_code\":{},\"verification_uri\":{},\"error\":{}}}",
                json_str(&dl.user_code), json_str(&dl.verification_uri), json_str(&dl.error)
            );
            respond(&mut s, 200, "application/json", &j);
        }
        ("POST", "/api/teams/logout") => {
            teams.disconnect();
            respond(&mut s, 200, "application/json", "{\"ok\":true}");
        }
        ("GET", "/api/pin") => {
            let p = pin_state().lock().unwrap().clone();
            let j = format!("{{\"rev\":{},\"mode\":{},\"text\":{}}}", p.rev, json_str(if p.img { "img" } else { "text" }), json_str(&p.note));
            respond(&mut s, 200, "application/json", &j);
        }
        ("POST", "/api/pin") => {
            let bj = parse_json(&body);
            let txt = bj.as_ref().and_then(|j| j.get("text")).and_then(|v| v.s()).unwrap_or("").to_string();
            if txt.trim().is_empty() {
                respond(&mut s, 200, "application/json", "{\"ok\":false,\"error\":\"empty text\"}");
            } else {
                pin_set_text(&txt);
                respond(&mut s, 200, "application/json", "{\"ok\":true}");
            }
        }
        ("GET", "/api/symbols") => {
            let q = query.get("q").cloned().unwrap_or_default();
            let mut items: Vec<String> = Vec::new();
            if !q.is_empty() {
                let url = format!("https://query1.finance.yahoo.com/v1/finance/search?q={}&quotesCount=8&newsCount=0", urlenc(&q));
                if let Some(txt) = curl(&url, 8) {
                    if let Some(j) = parse_json(&txt) {
                        if let Some(arr) = j.get("quotes").and_then(|v| v.arr()) {
                            for it in arr {
                                let Some(sym) = it.get("symbol").and_then(|v| v.s()) else { continue };
                                if it.get("quoteType").and_then(|v| v.s()) == Some("CRYPTOCURRENCY") { continue; }
                                let name = it.get("shortname").or_else(|| it.get("longname")).and_then(|v| v.s()).unwrap_or("");
                                let exch = it.get("exchDisp").and_then(|v| v.s()).unwrap_or("");
                                items.push(format!("{{\"symbol\":{},\"name\":{},\"exch\":{}}}", json_str(sym), json_str(name), json_str(exch)));
                            }
                        }
                    }
                }
            }
            if items.is_empty() && !q.is_empty() {
                items.push(format!("{{\"symbol\":{},\"name\":{},\"exch\":\"\"}}", json_str(&q.to_uppercase()), json_str(&q)));
            }
            respond(&mut s, 200, "application/json", &format!("[{}]", items.join(",")));
        }
        _ => respond(&mut s, 404, "text/plain", "not found\n"),
    }
}

fn ui_loop(cfgs: Arc<Mutex<Config>>, st: Arc<Mutex<State>>, teams: Arc<TeamsHub>) {
    let (bind, port) = { let c = cfgs.lock().unwrap(); (c.ui_bind.clone(), c.ui_port) };
    let addr = format!("{}:{}", bind, port);
    let listener = match TcpListener::bind(&addr) {
        Ok(l) => l,
        Err(e) => { eprintln!("kt3hub: companion UI cannot bind {}: {}", addr, e); return; }
    };
    eprintln!("kt3hub: companion UI on http://{}/", addr);
    for conn in listener.incoming() {
        if let Ok(s) = conn {
            let cfgs = cfgs.clone();
            let st = st.clone();
            let teams = teams.clone();
            thread::spawn(move || handle_ui(s, cfgs, st, teams));
        }
    }
}

fn main() {
    let cfg0 = load_config();
    eprintln!("kt3hub: binding {}:{}  token {}  place {}  stocks {}  units {}", cfg0.bind, cfg0.port, if cfg0.token.is_empty() { "(none)" } else { "(set)" }, cfg0.place, cfg0.stocks.len(), cfg0.units);
    eprintln!("kt3hub: config at {}  cache at {}", conf_path().display(), cache_dir().display());
    let cfgs = Arc::new(Mutex::new(cfg0));
    let st = Arc::new(Mutex::new(State::default()));
    let bridge = WinBridge::start(cache_dir());
    let teams = TeamsHub::new();

    if cfgs.lock().unwrap().auto_location {
        let cfgs = cfgs.clone();
        thread::spawn(move || {
            let mut c = cfgs.lock().unwrap().clone();
            if detect_location(&mut c) {
                save_config(&c);
                *cfgs.lock().unwrap() = c;
            }
        });
    }

    {
        let cfgs = cfgs.clone(); let teams = teams.clone(); let st = st.clone();
        thread::spawn(move || loop {
            let cfg = cfgs.lock().unwrap().clone();
            let tz_off = { let g = st.lock().unwrap(); if g.tz_offset_secs != 0 { g.tz_offset_secs } else { cfg.tz_offset_secs } };
            if cfg.teams_enabled { teams.sync(&cfg.ms_client_id, &cfg.ms_tenant, tz_off); }
            thread::sleep(Duration::from_secs(cfg.cal_refresh.max(30)));
        });
    }

    {
        let cfgs = cfgs.clone(); let st = st.clone();
        thread::spawn(move || loop {
            let cfg = cfgs.lock().unwrap().clone();
            let mut local = { st.lock().unwrap().clone() };
            fetch_weather(&cfg, &mut local);
            {
                let mut g = st.lock().unwrap();
                g.has_weather = local.has_weather; g.temp = local.temp; g.feels = local.feels;
                g.hum = local.hum; g.wind = local.wind; g.is_day = local.is_day;
                g.uv_idx = local.uv_idx; g.wind_dir = local.wind_dir; g.wind_gust = local.wind_gust;
                if local.tz_offset_secs != 0 { g.tz_offset_secs = local.tz_offset_secs; }
                g.cond = local.cond; g.desc = local.desc; g.sunrise = local.sunrise; g.sunset = local.sunset;
                g.days = local.days; g.hours = local.hours; g.has_air = local.has_air; g.pm25 = local.pm25; g.air_desc = local.air_desc;
                g.updated = now_epoch();
            }
            thread::sleep(Duration::from_secs(cfg.weather_refresh.max(10)));
        });
    }
    {
        let cfgs = cfgs.clone(); let st = st.clone();
        thread::spawn(move || loop {
            let cfg = cfgs.lock().unwrap().clone();
            let mut local = { st.lock().unwrap().clone() };
            fetch_stocks(&cfg, &mut local);
            {
                let mut g = st.lock().unwrap();
                g.idx = local.idx; g.stk = local.stk; g.win = local.win; g.lose = local.lose;
                if !local.mkt_state.is_empty() { g.mkt_state = local.mkt_state; }
            }
            thread::sleep(Duration::from_secs(cfg.stocks_refresh.max(10)));
        });
    }
    {
        let cfgs = cfgs.clone(); let st = st.clone();
        thread::spawn(move || loop {
            let cfg = cfgs.lock().unwrap().clone();
            let mut local = { st.lock().unwrap().clone() };
            fetch_calendar(&cfg, &mut local);
            {
                let mut g = st.lock().unwrap();
                g.cal = local.cal;
            }
            thread::sleep(Duration::from_secs(cfg.cal_refresh.max(30)));
        });
    }
    {
        let cfgs = cfgs.clone(); let st = st.clone();
        thread::spawn(move || {
            let mut sampler = PcSampler::new();
            let mut first = true;
            let mut high_secs = 0i32;
            let mut low_secs = 0i32;
            let mut armed = false;
            loop {
                if !first {
                    let cfg = cfgs.lock().unwrap().clone();
                    let mut pc = { st.lock().unwrap().pc.clone() };
                    sampler.sample_win(&cfg, &mut pc);
                    let mut g = st.lock().unwrap();
                    let busy = pc.gpu_power > 35 || pc.net_rx_mbps > 20.0;
                    if busy {
                        high_secs += 1; low_secs = 0;
                        if high_secs >= 15 { armed = true; }
                    } else {
                        low_secs += 1; high_secs = 0;
                        if armed && low_secs >= 4 {
                            g.job_banner = "Render / Download finished".into();
                            g.job_done_until = now_epoch() + 45;
                            armed = false;
                        }
                    }
                    if !g.job_banner.is_empty() && now_epoch() >= g.job_done_until { g.job_banner.clear(); }
                    g.pc = pc;
                }
                first = false;
                thread::sleep(Duration::from_secs(1));
            }
        });
    }
    {
        let cfgs = cfgs.clone(); let st = st.clone(); let teams = teams.clone();
        thread::spawn(move || ui_loop(cfgs, st, teams));
    }

    let (bind, port) = { let c = cfgs.lock().unwrap(); (c.bind.clone(), c.port) };
    let addr = format!("{}:{}", bind, port);
    let listener = match TcpListener::bind(&addr) {
        Ok(l) => l,
        Err(e) => { eprintln!("kt3hub: cannot bind {}: {} (is the Kindle USB adapter up with that IP?)", addr, e); std::process::exit(1); }
    };
    eprintln!("kt3hub: Kindle API on http://{}/state", addr);
    for conn in listener.incoming() {
        if let Ok(s) = conn {
            let st = st.clone();
            let cfgs = cfgs.clone();
            let bridge = bridge.clone();
            let teams = teams.clone();
            thread::spawn(move || handle_client(s, st, cfgs, bridge, teams));
        }
    }
}
