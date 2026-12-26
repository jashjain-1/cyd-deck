// teams.rs: zero-crate Microsoft Graph Device Code OAuth + Meetings / To Do / Edu Assignments.

use std::fs;
use std::path::PathBuf;
use std::process::Command;
use std::sync::{Arc, Mutex};
use std::thread;
use std::time::Duration;

#[derive(Clone, Default)]
pub struct TeamsMeeting {
    pub time: String,
    pub title: String,
    pub online: bool,
}

#[derive(Clone, Default)]
pub struct TeamsTask {
    pub kind: String,   // "ASSIGN" | "TODO"
    pub title: String,
    pub due: String,
    pub status: String, // "working" | "returned" | "open"
}

#[derive(Clone, Default)]
pub struct TeamsState {
    pub connected: bool,
    pub account: String,
    pub last_error: String,
    pub meetings: Vec<TeamsMeeting>,
    pub tasks: Vec<TeamsTask>,
    pub updated: i64,
}

#[derive(Clone, Default)]
pub struct DeviceLogin {
    pub pending: bool,
    pub user_code: String,
    pub verification_uri: String,
    pub error: String,
    pub expires_at: i64,
}

#[derive(Clone, Default)]
struct TokenStore {
    access_token: String,
    refresh_token: String,
    expires_at: i64,
    account: String,
}

pub struct TeamsHub {
    pub state: Arc<Mutex<TeamsState>>,
    pub login: Arc<Mutex<DeviceLogin>>,
    token: Arc<Mutex<TokenStore>>,
}

fn token_path() -> PathBuf { crate::cache_dir().join("ms_token.json") }
fn teams_cache_path() -> PathBuf { crate::cache_dir().join("teams_cache.tsv") }

fn curl_post_form(url: &str, body: &str, timeout_s: u64) -> Option<String> {
    let mut cmd = Command::new(crate::CURL);
    cmd.args(["-sS", "-L", "--max-time", &timeout_s.to_string(), "-X", "POST",
              "-H", "Content-Type: application/x-www-form-urlencoded", "-d", body, url]);
    if let Some(o) = crate::run_hidden(&mut cmd) {
        let s = String::from_utf8_lossy(&o.stdout).to_string();
        if !s.trim().is_empty() { return Some(s); }
    }
    None
}

fn curl_bearer(url: &str, token: &str, extra_hdr: Option<&str>, timeout_s: u64) -> Option<String> {
    let auth = format!("Authorization: Bearer {}", token);
    let mut cmd = Command::new(crate::CURL);
    cmd.args(["-sS", "-L", "--max-time", &timeout_s.to_string(), "-H", &auth]);
    if let Some(h) = extra_hdr { cmd.args(["-H", h]); }
    cmd.arg(url);
    if let Some(o) = crate::run_hidden(&mut cmd) {
        if o.status.success() {
            let s = String::from_utf8_lossy(&o.stdout).to_string();
            if !s.trim().is_empty() { return Some(s); }
        }
    }
    None
}

fn save_tokens(ts: &TokenStore) {
    let _ = fs::create_dir_all(crate::cache_dir());
    let body = format!(
        "{{\"access_token\":{},\"refresh_token\":{},\"expires_at\":{},\"account\":{}}}",
        crate::json_str(&ts.access_token),
        crate::json_str(&ts.refresh_token),
        ts.expires_at,
        crate::json_str(&ts.account)
    );
    let _ = fs::write(token_path(), body);
}

fn load_tokens() -> TokenStore {
    let Ok(txt) = fs::read_to_string(token_path()) else { return TokenStore::default(); };
    let Some(j) = crate::parse_json(&txt) else { return TokenStore::default(); };
    TokenStore {
        access_token: j.get("access_token").and_then(|v| v.s()).unwrap_or("").into(),
        refresh_token: j.get("refresh_token").and_then(|v| v.s()).unwrap_or("").into(),
        expires_at: j.get("expires_at").map(|v| v.i()).unwrap_or(0),
        account: j.get("account").and_then(|v| v.s()).unwrap_or("").into(),
    }
}

fn iso_utc_str(epoch: i64) -> String {
    let (_, y, m, d, hh, mm, ss) = crate::local_parts(epoch, 0);
    format!("{:04}-{:02}-{:02}T{:02}:{:02}:{:02}Z", y, m, d, hh, mm, ss)
}

fn parse_graph_dt(raw: &str) -> Option<i64> {
    let clean = raw.trim().trim_end_matches('Z');
    let (dpart, tpart) = clean.split_once('T')?;
    let mut di = dpart.split('-');
    let y: i32 = di.next()?.parse().ok()?;
    let m: u32 = di.next()?.parse().ok()?;
    let d: u32 = di.next()?.parse().ok()?;
    let tp = tpart.split('.').next().unwrap_or(tpart);
    let mut ti = tp.split(':');
    let hh: i64 = ti.next().and_then(|v| v.parse().ok()).unwrap_or(0);
    let mm: i64 = ti.next().and_then(|v| v.parse().ok()).unwrap_or(0);
    let ss: i64 = ti.next().and_then(|v| v.parse().ok()).unwrap_or(0);
    Some(crate::days_from_civil(y, m, d) * 86400 + hh * 3600 + mm * 60 + ss)
}

fn fmt_due(raw: &str, tz_off: i64) -> String {
    if raw.is_empty() { return "No due date".into(); }
    if let Some(ep) = parse_graph_dt(raw) {
        let now = crate::now_epoch();
        let today = (now + tz_off).div_euclid(86400);
        let day = (ep + tz_off).div_euclid(86400);
        let (wd, _, m, d, hh, mm, _) = crate::local_parts(ep, tz_off);
        if day == today { return format!("Today {:02}:{:02}", hh, mm); }
        if day == today + 1 { return format!("Tmrw {:02}:{:02}", hh, mm); }
        return format!("{} {} {}", crate::DAYS[wd], d, crate::MONTHS[(m - 1) as usize]);
    }
    raw.chars().take(10).collect()
}

fn save_teams_cache(st: &TeamsState) {
    let _ = fs::create_dir_all(crate::cache_dir());
    let mut o = String::new();
    for m in &st.meetings {
        o.push_str(&format!("meet\t{}\t{}\t{}\n", m.time, m.title.replace('\t', " "), if m.online { 1 } else { 0 }));
    }
    for t in &st.tasks {
        o.push_str(&format!("task\t{}\t{}\t{}\t{}\n", t.kind, t.title.replace('\t', " "), t.due, t.status));
    }
    let _ = fs::write(teams_cache_path(), o);
}

fn load_teams_cache(st: &mut TeamsState) {
    let Ok(txt) = fs::read_to_string(teams_cache_path()) else { return; };
    for l in txt.lines() {
        let f: Vec<&str> = l.split('\t').collect();
        if f.first().copied() == Some("meet") && f.len() >= 4 {
            st.meetings.push(TeamsMeeting { time: f[1].into(), title: f[2].into(), online: f[3] == "1" });
        } else if f.first().copied() == Some("task") && f.len() >= 5 {
            st.tasks.push(TeamsTask { kind: f[1].into(), title: f[2].into(), due: f[3].into(), status: f[4].into() });
        }
    }
}

impl TeamsHub {
    pub fn new() -> Arc<Self> {
        let ts = load_tokens();
        let mut st = TeamsState {
            connected: !ts.refresh_token.is_empty(),
            account: ts.account.clone(),
            ..Default::default()
        };
        load_teams_cache(&mut st);
        Arc::new(TeamsHub {
            state: Arc::new(Mutex::new(st)),
            login: Arc::new(Mutex::new(DeviceLogin::default())),
            token: Arc::new(Mutex::new(ts)),
        })
    }

    pub fn disconnect(&self) {
        *self.token.lock().unwrap() = TokenStore::default();
        *self.login.lock().unwrap() = DeviceLogin::default();
        *self.state.lock().unwrap() = TeamsState::default();
        let _ = fs::remove_file(token_path());
        let _ = fs::remove_file(teams_cache_path());
    }

    pub fn start_login(self: &Arc<Self>, client_id: &str, tenant: &str, tz_off: i64) -> DeviceLogin {
        let cid = if client_id.trim().is_empty() { "14d82eec-204b-4c2f-b7e8-296a70dab67e" } else { client_id.trim() };
        let ten = if tenant.trim().is_empty() { "common" } else { tenant.trim() };
        let url = format!("https://login.microsoftonline.com/{}/oauth2/v2.0/devicecode", crate::urlenc(ten));
        let scopes_full = "offline_access User.Read Calendars.Read Tasks.Read EduAssignments.Read";
        let scopes_base = "offline_access User.Read Calendars.Read Tasks.Read";

        let mut resp_json: Option<crate::J> = None;
        for sc in [scopes_full, scopes_base] {
            let body = format!("client_id={}&scope={}", crate::urlenc(cid), crate::urlenc(sc));
            if let Some(txt) = curl_post_form(&url, &body, 10) {
                if let Some(j) = crate::parse_json(&txt) {
                    if j.get("user_code").is_some() { resp_json = Some(j); break; }
                    resp_json = Some(j);
                }
            }
        }
        let Some(j) = resp_json else {
            let dl = DeviceLogin { error: "Could not reach login.microsoftonline.com".into(), ..Default::default() };
            *self.login.lock().unwrap() = dl.clone();
            return dl;
        };
        if let Some(uc) = j.get("user_code").and_then(|v| v.s()) {
            let dc = j.get("device_code").and_then(|v| v.s()).unwrap_or("").to_string();
            let vu = j.get("verification_uri").and_then(|v| v.s()).unwrap_or("https://microsoft.com/devicelogin").to_string();
            let exp = j.get("expires_in").map(|v| v.i()).unwrap_or(900);
            let mut iv = j.get("interval").map(|v| v.i()).unwrap_or(5).max(3) as u64;
            let dl = DeviceLogin {
                pending: true,
                user_code: uc.to_string(),
                verification_uri: vu,
                error: String::new(),
                expires_at: crate::now_epoch() + exp,
            };
            *self.login.lock().unwrap() = dl.clone();

            let hub = self.clone();
            let cid_s = cid.to_string();
            let ten_s = ten.to_string();
            thread::spawn(move || {
                let tok_url = format!("https://login.microsoftonline.com/{}/oauth2/v2.0/token", crate::urlenc(&ten_s));
                while crate::now_epoch() < hub.login.lock().unwrap().expires_at {
                    if !hub.login.lock().unwrap().pending { return; }
                    thread::sleep(Duration::from_secs(iv));
                    let body = format!(
                        "grant_type=urn:ietf:params:oauth:grant-type:device_code&client_id={}&device_code={}",
                        crate::urlenc(&cid_s), crate::urlenc(&dc)
                    );
                    let Some(txt) = curl_post_form(&tok_url, &body, 10) else { continue };
                    let Some(tj) = crate::parse_json(&txt) else { continue };
                    if let Some(at) = tj.get("access_token").and_then(|v| v.s()) {
                        let rt = tj.get("refresh_token").and_then(|v| v.s()).unwrap_or("").to_string();
                        let ex = tj.get("expires_in").map(|v| v.i()).unwrap_or(3600);
                        let mut acc = String::new();
                        if let Some(me) = curl_bearer("https://graph.microsoft.com/v1.0/me?$select=displayName,mail,userPrincipalName", at, None, 8) {
                            if let Some(mj) = crate::parse_json(&me) {
                                acc = mj.get("displayName").or_else(|| mj.get("mail")).or_else(|| mj.get("userPrincipalName"))
                                    .and_then(|v| v.s()).unwrap_or("").to_string();
                            }
                        }
                        let store = TokenStore {
                            access_token: at.to_string(),
                            refresh_token: rt,
                            expires_at: crate::now_epoch() + ex,
                            account: acc.clone(),
                        };
                        save_tokens(&store);
                        *hub.token.lock().unwrap() = store;
                        {
                            let mut lg = hub.login.lock().unwrap();
                            lg.pending = false; lg.error.clear();
                        }
                        {
                            let mut st = hub.state.lock().unwrap();
                            st.connected = true; st.account = acc; st.last_error.clear();
                        }
                        hub.sync(&cid_s, &ten_s, tz_off);
                        return;
                    } else if let Some(err) = tj.get("error").and_then(|v| v.s()) {
                        match err {
                            "authorization_pending" => continue,
                            "slow_down" => { iv += 3; continue; }
                            _ => {
                                let desc = tj.get("error_description").and_then(|v| v.s()).unwrap_or(err).to_string();
                                let mut lg = hub.login.lock().unwrap();
                                lg.pending = false; lg.error = desc;
                                return;
                            }
                        }
                    }
                }
                let mut lg = hub.login.lock().unwrap();
                if lg.pending { lg.pending = false; lg.error = "Device code expired".into(); }
            });
            dl
        } else {
            let err = j.get("error_description").or_else(|| j.get("error")).and_then(|v| v.s()).unwrap_or("Auth failed").to_string();
            let dl = DeviceLogin { error: err, ..Default::default() };
            *self.login.lock().unwrap() = dl.clone();
            dl
        }
    }

    fn ensure_token(&self, client_id: &str, tenant: &str) -> Option<String> {
        let mut ts = self.token.lock().unwrap().clone();
        if ts.refresh_token.is_empty() && ts.access_token.is_empty() { return None; }
        let now = crate::now_epoch();
        if !ts.access_token.is_empty() && now + 120 < ts.expires_at {
            return Some(ts.access_token);
        }
        if ts.refresh_token.is_empty() { return None; }
        let cid = if client_id.trim().is_empty() { "14d82eec-204b-4c2f-b7e8-296a70dab67e" } else { client_id.trim() };
        let ten = if tenant.trim().is_empty() { "common" } else { tenant.trim() };
        let url = format!("https://login.microsoftonline.com/{}/oauth2/v2.0/token", crate::urlenc(ten));
        let body = format!(
            "grant_type=refresh_token&client_id={}&refresh_token={}",
            crate::urlenc(cid), crate::urlenc(&ts.refresh_token)
        );
        let txt = curl_post_form(&url, &body, 10)?;
        let j = crate::parse_json(&txt)?;
        if let Some(at) = j.get("access_token").and_then(|v| v.s()) {
            ts.access_token = at.to_string();
            if let Some(rt) = j.get("refresh_token").and_then(|v| v.s()) { ts.refresh_token = rt.to_string(); }
            ts.expires_at = now + j.get("expires_in").map(|v| v.i()).unwrap_or(3600);
            save_tokens(&ts);
            *self.token.lock().unwrap() = ts.clone();
            return Some(ts.access_token);
        }
        if let Some(err) = j.get("error_description").and_then(|v| v.s()) {
            self.state.lock().unwrap().last_error = err.chars().take(90).collect();
        }
        None
    }

    pub fn sync(&self, client_id: &str, tenant: &str, tz_off: i64) {
        let Some(tok) = self.ensure_token(client_id, tenant) else { return; };
        let now = crate::now_epoch();
        let today = (now + tz_off).div_euclid(86400);
        let mut meetings = Vec::new();
        let mut tasks = Vec::new();

        // 1. Calendar meetings (next 48h)
        let cal_url = format!(
            "https://graph.microsoft.com/v1.0/me/calendarView?startDateTime={}&endDateTime={}&$select=subject,start,isOnlineMeeting&$orderby=start/dateTime&$top=20",
            crate::urlenc(&iso_utc_str(now - 1800)),
            crate::urlenc(&iso_utc_str(now + 2 * 86400))
        );
        if let Some(txt) = curl_bearer(&cal_url, &tok, Some("Prefer: outlook.timezone=\"UTC\""), 10) {
            if let Some(j) = crate::parse_json(&txt) {
                if let Some(arr) = j.get("value").and_then(|v| v.arr()) {
                    for ev in arr {
                        let subj = ev.get("subject").and_then(|v| v.s()).unwrap_or("Meeting").trim();
                        let online = ev.get("isOnlineMeeting").map(|v| v.truthy()).unwrap_or(false);
                        let dt = ev.get("start").and_then(|v| v.get("dateTime")).and_then(|v| v.s()).unwrap_or("");
                        if let Some(ep) = parse_graph_dt(dt) {
                            let (wd, _, _, _, hh, mm, _) = crate::local_parts(ep, tz_off);
                            let day = (ep + tz_off).div_euclid(86400);
                            let tstr = if day == today { format!("{:02}:{:02}", hh, mm) } else { format!("{} {:02}:{:02}", crate::DAYS[wd], hh, mm) };
                            meetings.push(TeamsMeeting { time: tstr, title: subj.replace(['\t', '\r', '\n'], " "), online });
                        }
                    }
                }
            }
        }

        // 2. Education Assignments (work/school EDU accounts; harmlessly skipped on personal accounts)
        if let Some(txt) = curl_bearer("https://graph.microsoft.com/v1.0/education/me/assignments?$expand=submissions&$select=displayName,dueDateTime,status", &tok, None, 10) {
            if let Some(j) = crate::parse_json(&txt) {
                if let Some(arr) = j.get("value").and_then(|v| v.arr()) {
                    for a in arr {
                        let status = a.get("status").and_then(|v| v.s()).unwrap_or("");
                        if status == "draft" { continue; }
                        let sub_st = a.get("submissions").and_then(|v| v.arr()).and_then(|s| s.first())
                            .and_then(|s| s.get("status")).and_then(|v| v.s()).unwrap_or("working");
                        if sub_st == "submitted" { continue; }
                        let title = a.get("displayName").and_then(|v| v.s()).unwrap_or("Assignment");
                        let due = a.get("dueDateTime").and_then(|v| v.s()).unwrap_or("");
                        tasks.push(TeamsTask {
                            kind: "ASSIGN".into(),
                            title: title.replace(['\t', '\r', '\n'], " "),
                            due: fmt_due(due, tz_off),
                            status: sub_st.into(),
                        });
                    }
                }
            }
        }

        // 3. Microsoft To Do incomplete tasks
        if let Some(ltxt) = curl_bearer("https://graph.microsoft.com/v1.0/me/todo/lists?$top=6", &tok, None, 8) {
            if let Some(lj) = crate::parse_json(&ltxt) {
                if let Some(larr) = lj.get("value").and_then(|v| v.arr()) {
                    for lst in larr.iter().take(4) {
                        let Some(lid) = lst.get("id").and_then(|v| v.s()) else { continue };
                        let tu = format!("https://graph.microsoft.com/v1.0/me/todo/lists/{}/tasks?$filter=status%20ne%20%27completed%27&$select=title,dueDateTime,status&$top=10", crate::urlenc(lid));
                        if let Some(ttxt) = curl_bearer(&tu, &tok, None, 8) {
                            if let Some(tj) = crate::parse_json(&ttxt) {
                                if let Some(tarr) = tj.get("value").and_then(|v| v.arr()) {
                                    for t in tarr {
                                        let title = t.get("title").and_then(|v| v.s()).unwrap_or("Task");
                                        let due = t.get("dueDateTime").and_then(|v| v.get("dateTime")).and_then(|v| v.s()).unwrap_or("");
                                        tasks.push(TeamsTask {
                                            kind: "TODO".into(),
                                            title: title.replace(['\t', '\r', '\n'], " "),
                                            due: fmt_due(due, tz_off),
                                            status: "open".into(),
                                        });
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }

        let mut g = self.state.lock().unwrap();
        g.connected = true;
        g.meetings = meetings;
        g.tasks = tasks;
        g.updated = now;
        save_teams_cache(&g);
    }
}
