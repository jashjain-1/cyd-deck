// win_bridge.rs: single persistent Windows PowerShell bridge for SMTC media + 1-bpp album art,
// Core Audio speaker volume & mic mute, Windows UserNotificationListener, call UIA/hotkeys, and app deck.

use std::fs::{File, OpenOptions};
use std::io::{BufRead, BufReader, Read, Write};
use std::path::{Path, PathBuf};
use std::process::{ChildStderr, ChildStdin, Command, Stdio};
use std::sync::{Arc, Mutex};
use std::thread;
use std::time::{Duration, SystemTime, UNIX_EPOCH};

/// Upper bound for one bridge stderr log; a second capped copy is kept as `.prev.log`.
const BRIDGE_STDERR_CAP: u64 = 256 * 1024;

#[derive(Clone, Default)]
pub struct MediaState {
    pub rev: i64,
    pub state: String,   // "playing" | "paused" | "stopped"
    pub title: String,
    pub artist: String,
    pub album: String,
    pub app: String,
    pub pos: i32,
    pub dur: i32,
    pub vol: i32,
    pub spk_muted: bool,
    pub mic_muted: bool,
    pub art_id: String,
    pub art_rev: i64,
    pub art_bytes: Vec<u8>, // exact 11400 bytes (300x300 1-bpp MSB-first) when present
    pub art_rgb96: Vec<u8>, // exact 18432 bytes (96x96 RGB565 LE) for color ESP32 CYD
    pub sample_epoch_ms: i64,
}

#[derive(Clone, Default)]
pub struct WinNotif {
    pub id: String,
    pub app: String,
    pub title: String,
    pub body: String,
    pub age: String,
    pub is_call: bool,
}

#[derive(Clone, Default)]
pub struct CallState {
    pub active: bool,
    pub id: String,
    pub app: String,
    pub caller: String,
    pub status: String, // "ringing" | "active"
}

#[derive(Clone)]
pub struct WinLiveState {
    pub media: MediaState,
    pub call: CallState,
    pub notifs: Vec<WinNotif>,
    pub brightness: i32,
    pub clips: Vec<String>,
    pub clip_img: Vec<u8>,
    pub clip_img_rev: i64,
    pub power_plan: String,
    pub audio_dev: String,
    pub locked: bool,
}

impl Default for WinLiveState {
    fn default() -> Self {
        Self {
            media: MediaState::default(),
            call: CallState::default(),
            notifs: Vec::new(),
            brightness: -1,
            clips: Vec::new(),
            clip_img: Vec::new(),
            clip_img_rev: 0,
            power_plan: String::new(),
            audio_dev: String::new(),
            locked: false,
        }
    }
}

pub struct WinBridge {
    pub live: Arc<Mutex<WinLiveState>>,
    stdin: Mutex<Option<ChildStdin>>,
}

fn now_ms() -> i64 {
    SystemTime::now().duration_since(UNIX_EPOCH).map(|d| d.as_millis() as i64).unwrap_or(0)
}

fn clean_field(s: &str) -> String {
    s.replace(['\t', '\r', '\n'], " ").trim().to_string()
}

#[cfg(windows)]
const BRIDGE_PS1: &str = r##"param([string]$CacheDir)
$ErrorActionPreference = 'SilentlyContinue'
[Console]::OutputEncoding = [System.Text.Encoding]::UTF8
[Console]::InputEncoding  = [System.Text.Encoding]::UTF8
Add-Type -AssemblyName System.Runtime.WindowsRuntime
Add-Type -AssemblyName System.Drawing
Add-Type -AssemblyName UIAutomationClient
Add-Type -AssemblyName UIAutomationTypes

Add-Type -TypeDefinition @"
using System;
using System.Collections.Concurrent;
using System.Collections.Generic;
using System.Drawing;
using System.Drawing.Drawing2D;
using System.Drawing.Imaging;
using System.IO;
using System.Runtime.InteropServices;
using System.Threading;

[Guid("5CDF2C82-841E-4546-9722-0CF74078229A"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
interface IAudioEp {
    int f0(); int f1(); int f2(); int f3();
    int SetMasterVolumeLevelScalar(float fLevel, ref Guid ctx);
    int f5();
    int GetMasterVolumeLevelScalar(out float pfLevel);
    int f7(); int f8(); int f9(); int f10();
    int SetMute(int bMute, ref Guid ctx);
    int GetMute(out int pbMute);
}
[Guid("D666063F-1587-4E43-81F1-B948E807363F"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
interface IMMDev {
    int Activate(ref Guid iid, int cls, IntPtr p, [MarshalAs(UnmanagedType.IUnknown)] out object iface);
}
[Guid("A95664D2-9614-4F35-A746-DE8DB63617E6"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
interface IMMDevEnum {
    int f0();
    int GetDefaultAudioEndpoint(int flow, int role, out IMMDev dev);
}
[ComImport, Guid("BCDE0395-E52F-467C-8E3D-C4579291692E")] class MMDevEnumCom {}

public static class Kt3In {
    static readonly ConcurrentQueue<string> Q = new ConcurrentQueue<string>();
    static Thread _t;
    public static void Start() {
        if (_t != null) return;
        _t = new Thread(() => {
            try {
                string l;
                while ((l = Console.In.ReadLine()) != null) Q.Enqueue(l);
            } catch {}
            Q.Enqueue("__EOF__");
        });
        _t.IsBackground = true;
        _t.Start();
    }
    public static string Next() {
        string s;
        return Q.TryDequeue(out s) ? s : null;
    }
}

[Guid("A95664D2-9614-4F35-A746-DE8DB63617E6"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
interface IMMDevEnum2 {
    int EnumAudioEndpoints(int dataFlow, int stateMask, out IMMDevColl devices);
    int GetDefaultAudioEndpoint(int dataFlow, int role, out IMMDev2 dev);
    int GetDevice([MarshalAs(UnmanagedType.LPWStr)] string id, out IMMDev2 dev);
    int RegisterEndpointNotificationCallback(IntPtr c);
    int UnregisterEndpointNotificationCallback(IntPtr c);
}
[Guid("0BD7A1BE-7A1A-44DB-8397-CC5392387B5E"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
interface IMMDevColl {
    int GetCount(out int count);
    int Item(int index, out IMMDev2 dev);
}
[Guid("D666063F-1587-4E43-81F1-B948E807363F"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
interface IMMDev2 {
    int Activate(ref Guid iid, int clsCtx, IntPtr p, [MarshalAs(UnmanagedType.IUnknown)] out object iface);
    int OpenPropertyStore(int access, out IPropStore store);
    int GetId([MarshalAs(UnmanagedType.LPWStr)] out string id);
    int GetState(out int state);
}
[Guid("886d8eeb-8cf2-4446-8d02-cdba1dbdcf99"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
interface IPropStore {
    int GetCount(out int c);
    int GetAt(int i, out PROPKEY key);
    int GetValue(ref PROPKEY key, out PROPVAR var);
    int SetValue(ref PROPKEY key, ref PROPVAR var);
    int Commit();
}
[StructLayout(LayoutKind.Sequential)] struct PROPKEY { public Guid fmtid; public int pid; }
[StructLayout(LayoutKind.Sequential)] struct PROPVAR { public short vt; public short r1; public short r2; public short r3; public IntPtr p; public IntPtr p2; }
[Guid("F8679F50-850A-41CF-9C72-430F290290C8"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
interface IPolicyConfig {
    int f0(); int f1(); int f2(); int f3(); int f4(); int f5(); int f6(); int f7(); int f8(); int f9();
    int SetDefaultEndpoint([MarshalAs(UnmanagedType.LPWStr)] string id, int role);
    int f11();
}
[ComImport, Guid("870af99c-171d-4f9e-af0d-e63df40c2bc9")] class PolicyConfigClient {}

public static class Kt3Clip {
    [DllImport("user32.dll")] static extern uint GetClipboardSequenceNumber();
    public static volatile int TextSeq = 0;
    public static volatile string LastText = "";
    public static volatile int ImgSeq = 0;
    static string PinFile = "";
    static Thread _t;
    public static void Start(string pinFile) {
        PinFile = pinFile;
        if (_t != null) return;
        _t = new Thread(() => {
            uint last = GetClipboardSequenceNumber();
            while (true) {
                try {
                    uint seq = GetClipboardSequenceNumber();
                    if (seq != last) {
                        last = seq;
                        string txt = "";
                        try { if (System.Windows.Forms.Clipboard.ContainsText()) txt = System.Windows.Forms.Clipboard.GetText(); } catch {}
                        if (!string.IsNullOrEmpty(txt) && txt != LastText) { LastText = txt; TextSeq++; }
                        try {
                            if (System.Windows.Forms.Clipboard.ContainsImage()) {
                                using (var img = System.Windows.Forms.Clipboard.GetImage()) {
                                    if (img != null && !string.IsNullOrEmpty(PinFile) && Kt3Win.DitherPinImage(img, PinFile)) ImgSeq++;
                                }
                            }
                        } catch {}
                    }
                } catch {}
                Thread.Sleep(350);
            }
        });
        _t.SetApartmentState(ApartmentState.STA);
        _t.IsBackground = true;
        _t.Start();
    }
}

public static class Kt3Win {
    [DllImport("user32.dll")] static extern void keybd_event(byte vk, byte scan, uint flags, UIntPtr extra);
    [DllImport("user32.dll")] public static extern bool LockWorkStation();
    [DllImport("user32.dll")] static extern IntPtr SendMessage(IntPtr hWnd, uint msg, IntPtr wParam, IntPtr lParam);

    public static void SendVk(byte vk, bool up) { keybd_event(vk, 0, up ? 2u : 0u, UIntPtr.Zero); }
    public static void TapVk(byte vk) { SendVk(vk, false); SendVk(vk, true); }
    public static void Chord(byte mod1, byte mod2, byte vk) {
        SendVk(mod1, false); if (mod2 != 0) SendVk(mod2, false);
        TapVk(vk);
        if (mod2 != 0) SendVk(mod2, true); SendVk(mod1, true);
    }
    public static void DisplaySleep() { SendMessage((IntPtr)0xFFFF, 0x0112u, (IntPtr)0xF170, (IntPtr)2); }

    static IAudioEp Ep(int flow) {
        var en = (IMMDevEnum)(new MMDevEnumCom());
        IMMDev dev; en.GetDefaultAudioEndpoint(flow, 1, out dev);
        object o; var g = typeof(IAudioEp).GUID;
        dev.Activate(ref g, 23, IntPtr.Zero, out o);
        return (IAudioEp)o;
    }
    public static int GetVol() { try { float v; Ep(0).GetMasterVolumeLevelScalar(out v); return (int)Math.Round(v * 100); } catch { return 50; } }
    public static void SetVol(int pct) { try { var g = Guid.Empty; Ep(0).SetMasterVolumeLevelScalar(Math.Max(0, Math.Min(100, pct)) / 100f, ref g); } catch {} }
    public static bool GetMute(int flow) { try { int m; Ep(flow).GetMute(out m); return m != 0; } catch { return false; } }
    public static void SetMute(int flow, bool m) { try { var g = Guid.Empty; Ep(flow).SetMute(m ? 1 : 0, ref g); } catch {} }

    [DllImport("user32.dll", SetLastError = true)] static extern IntPtr OpenInputDesktop(uint flags, bool inherit, uint access);
    [DllImport("user32.dll")] static extern bool CloseDesktop(IntPtr h);
    public static bool GetDesktopLocked() {
        IntPtr h = OpenInputDesktop(0, false, 0x0001);
        if (h == IntPtr.Zero) return true;
        CloseDesktop(h);
        return false;
    }

    public static List<string> AudioDevices = new List<string>();
    public static List<string> AudioIds = new List<string>();
    public static int AudioIdx = 0;
    public static string RefreshAudio() {
        try {
            var en = (IMMDevEnum2)(new MMDevEnumCom());
            IMMDevColl coll; en.EnumAudioEndpoints(0, 1, out coll);
            int n; coll.GetCount(out n);
            AudioDevices.Clear(); AudioIds.Clear();
            for (int i = 0; i < n; i++) {
                IMMDev2 dev; coll.Item(i, out dev);
                string id; dev.GetId(out id);
                IPropStore ps; dev.OpenPropertyStore(0, out ps);
                PROPKEY key = new PROPKEY(); key.fmtid = new Guid("a45c254e-df1c-4efd-8020-67d146a850e0"); key.pid = 14;
                PROPVAR v; ps.GetValue(ref key, out v);
                string name = v.p != IntPtr.Zero ? Marshal.PtrToStringUni(v.p) : id;
                AudioIds.Add(id); AudioDevices.Add(name);
            }
            IMMDev2 def; en.GetDefaultAudioEndpoint(0, 1, out def);
            string did; def.GetId(out did);
            AudioIdx = AudioIds.IndexOf(did); if (AudioIdx < 0) AudioIdx = 0;
            return AudioDevices.Count > 0 ? AudioDevices[AudioIdx] : "";
        } catch { return ""; }
    }
    public static string NextAudio() {
        try {
            if (AudioIds.Count == 0) RefreshAudio();
            if (AudioIds.Count == 0) return "";
            AudioIdx = (AudioIdx + 1) % AudioIds.Count;
            var pc = (IPolicyConfig)(new PolicyConfigClient());
            for (int role = 0; role < 3; role++) pc.SetDefaultEndpoint(AudioIds[AudioIdx], role);
            return AudioDevices[AudioIdx];
        } catch { return ""; }
    }

    public static bool DitherPinImage(Image img, string outPath) {
        try { using (var ms = new MemoryStream()) { img.Save(ms, System.Drawing.Imaging.ImageFormat.Png); return DitherPin(ms.ToArray(), outPath); } } catch { return false; }
    }
    public static bool DitherPin(byte[] raw, string outPath) {
        try {
            using (var ms = new MemoryStream(raw))
            using (var srcImg = Image.FromStream(ms))
            using (var bmp = new Bitmap(480, 300)) {
                using (var g = Graphics.FromImage(bmp)) {
                    g.InterpolationMode = InterpolationMode.HighQualityBicubic;
                    g.Clear(Color.White);
                    double sw = srcImg.Width, sh = srcImg.Height;
                    double scale = Math.Max(480.0 / sw, 300.0 / sh);
                    double dw = sw * scale, dh = sh * scale;
                    g.DrawImage(srcImg, (float)((480 - dw) / 2), (float)((300 - dh) / 2), (float)dw, (float)dh);
                }
                var lum = new double[480 * 300];
                for (int y = 0; y < 300; y++) for (int x = 0; x < 480; x++) { Color c = bmp.GetPixel(x, y); lum[y * 480 + x] = 0.299 * c.R + 0.587 * c.G + 0.114 * c.B; }
                var packed = new byte[60 * 300];
                for (int y = 0; y < 300; y++) for (int x = 0; x < 480; x++) {
                    int idx = y * 480 + x;
                    double oldP = lum[idx];
                    double newP = oldP < 128.0 ? 0.0 : 255.0;
                    if (newP < 128.0) packed[y * 60 + (x >> 3)] |= (byte)(1 << (7 - (x & 7)));
                    double err = oldP - newP;
                    if (x + 1 < 480) lum[idx + 1] += err * 7.0 / 16.0;
                    if (y + 1 < 300) {
                        if (x > 0) lum[(y + 1) * 480 + x - 1] += err * 3.0 / 16.0;
                        lum[(y + 1) * 480 + x] += err * 5.0 / 16.0;
                        if (x + 1 < 480) lum[(y + 1) * 480 + x + 1] += err * 1.0 / 16.0;
                    }
                }
                File.WriteAllBytes(outPath, packed);
                return true;
            }
        } catch { return false; }
    }

    public static bool Dither300(byte[] raw, string outPath) {
        try {
            using (var ms = new MemoryStream(raw))
            using (var src = new Bitmap(ms))
            using (var bmp = new Bitmap(300, 300, PixelFormat.Format32bppRgb)) {
                int sw = src.Width, sh = src.Height;
                if (sw <= 0 || sh <= 0) return false;
                int crop = Math.Min(sw, sh);
                int sx = (sw - crop) / 2, sy = (sh - crop) / 2;
                using (var g = Graphics.FromImage(bmp)) {
                    g.InterpolationMode = InterpolationMode.HighQualityBicubic;
                    g.PixelOffsetMode = PixelOffsetMode.HighQuality;
                    g.Clear(Color.White);
                    g.DrawImage(src, new Rectangle(0, 0, 300, 300), new Rectangle(sx, sy, crop, crop), GraphicsUnit.Pixel);
                }
                var rect = new Rectangle(0, 0, 300, 300);
                var bd = bmp.LockBits(rect, ImageLockMode.ReadOnly, PixelFormat.Format32bppRgb);
                var lum = new double[300 * 300];
                double minL = 255.0, maxL = 0.0;
                try {
                    var px = new byte[bd.Stride * 300];
                    Marshal.Copy(bd.Scan0, px, 0, px.Length);
                    for (int y = 0; y < 300; y++) {
                        int row = y * bd.Stride;
                        for (int x = 0; x < 300; x++) {
                            int i = row + x * 4;
                            double l = 0.114 * px[i] + 0.587 * px[i + 1] + 0.299 * px[i + 2];
                            lum[y * 300 + x] = l;
                            if (l < minL) minL = l;
                            if (l > maxL) maxL = l;
                        }
                    }
                } finally {
                    bmp.UnlockBits(bd);
                }
                if (maxL - minL > 24.0 && maxL - minL < 220.0) {
                    double scale = 255.0 / (maxL - minL);
                    for (int i = 0; i < lum.Length; i++) lum[i] = Math.Max(0.0, Math.Min(255.0, (lum[i] - minL) * scale));
                }
                var packed = new byte[38 * 300];
                for (int y = 0; y < 300; y++) {
                    for (int x = 0; x < 300; x++) {
                        int idx = y * 300 + x;
                        double oldP = lum[idx];
                        double newP = oldP < 128.0 ? 0.0 : 255.0;
                        if (newP < 128.0) packed[y * 38 + (x >> 3)] |= (byte)(1 << (7 - (x & 7)));
                        double err = (oldP - newP) * 0.90;
                        if (x + 1 < 300) lum[idx + 1] += err * 7.0 / 16.0;
                        if (y + 1 < 300) {
                            if (x > 0) lum[(y + 1) * 300 + x - 1] += err * 3.0 / 16.0;
                            lum[(y + 1) * 300 + x] += err * 5.0 / 16.0;
                            if (x + 1 < 300) lum[(y + 1) * 300 + x + 1] += err * 1.0 / 16.0;
                        }
                    }
                }
                File.WriteAllBytes(outPath, packed);
                // Also save 96x96 RGB565 LE color thumbnail for ESP32 CYD
                string rgbPath = Path.Combine(Path.GetDirectoryName(outPath), "art_cur_rgb96.bin");
                using (var thumb = new Bitmap(96, 96, PixelFormat.Format32bppRgb)) {
                    using (var tg = Graphics.FromImage(thumb)) {
                        tg.InterpolationMode = InterpolationMode.HighQualityBicubic;
                        tg.PixelOffsetMode = PixelOffsetMode.HighQuality;
                        tg.Clear(Color.Black);
                        tg.DrawImage(src, new Rectangle(0, 0, 96, 96), new Rectangle(sx, sy, crop, crop), GraphicsUnit.Pixel);
                    }
                    var tbd = thumb.LockBits(new Rectangle(0, 0, 96, 96), ImageLockMode.ReadOnly, PixelFormat.Format32bppRgb);
                    try {
                        var tpx = new byte[tbd.Stride * 96];
                        Marshal.Copy(tbd.Scan0, tpx, 0, tpx.Length);
                        var out565 = new byte[96 * 96 * 2];
                        int k = 0;
                        for (int y = 0; y < 96; y++) {
                            int row = y * tbd.Stride;
                            for (int x = 0; x < 96; x++) {
                                int i = row + x * 4;
                                int b = tpx[i], g = tpx[i + 1], r = tpx[i + 2];
                                ushort c = (ushort)(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3));
                                out565[k++] = (byte)(c & 0xFF);
                                out565[k++] = (byte)((c >> 8) & 0xFF);
                            }
                        }
                        File.WriteAllBytes(rgbPath, out565);
                    } finally {
                        thumb.UnlockBits(tbd);
                    }
                }
                return true;
            }
        } catch { return false; }
    }

    // Decodes BGRA8 pixels obtained from WinRT BitmapDecoder (supports WebP/AVIF/JPEG/PNG/BMP/GIF)
    public static bool DitherFromBgra(byte[] bgra, int sw, int sh, string outPath) {
        try {
            if (bgra == null || sw <= 0 || sh <= 0 || bgra.Length < sw * sh * 4) return false;
            using (var src = new Bitmap(sw, sh, PixelFormat.Format32bppRgb)) {
                var sbd = src.LockBits(new Rectangle(0, 0, sw, sh), ImageLockMode.WriteOnly, PixelFormat.Format32bppRgb);
                try {
                    if (sbd.Stride == sw * 4) {
                        Marshal.Copy(bgra, 0, sbd.Scan0, sw * sh * 4);
                    } else {
                        for (int y = 0; y < sh; y++) {
                            Marshal.Copy(bgra, y * sw * 4, IntPtr.Add(sbd.Scan0, y * sbd.Stride), sw * 4);
                        }
                    }
                } finally {
                    src.UnlockBits(sbd);
                }
                int crop = Math.Min(sw, sh);
                int sx = (sw - crop) / 2, sy = (sh - crop) / 2;
                using (var bmp = new Bitmap(300, 300, PixelFormat.Format32bppRgb)) {
                    using (var g = Graphics.FromImage(bmp)) {
                        g.InterpolationMode = InterpolationMode.HighQualityBicubic;
                        g.PixelOffsetMode = PixelOffsetMode.HighQuality;
                        g.Clear(Color.White);
                        g.DrawImage(src, new Rectangle(0, 0, 300, 300), new Rectangle(sx, sy, crop, crop), GraphicsUnit.Pixel);
                    }
                    var rect = new Rectangle(0, 0, 300, 300);
                    var bd = bmp.LockBits(rect, ImageLockMode.ReadOnly, PixelFormat.Format32bppRgb);
                    var lum = new double[300 * 300];
                    double minL = 255.0, maxL = 0.0;
                    try {
                        var px = new byte[bd.Stride * 300];
                        Marshal.Copy(bd.Scan0, px, 0, px.Length);
                        for (int y = 0; y < 300; y++) {
                            int row = y * bd.Stride;
                            for (int x = 0; x < 300; x++) {
                                int i = row + x * 4;
                                double l = 0.114 * px[i] + 0.587 * px[i + 1] + 0.299 * px[i + 2];
                                lum[y * 300 + x] = l;
                                if (l < minL) minL = l;
                                if (l > maxL) maxL = l;
                            }
                        }
                    } finally {
                        bmp.UnlockBits(bd);
                    }
                    if (maxL - minL > 24.0 && maxL - minL < 220.0) {
                        double scale = 255.0 / (maxL - minL);
                        for (int i = 0; i < lum.Length; i++) lum[i] = Math.Max(0.0, Math.Min(255.0, (lum[i] - minL) * scale));
                    }
                    var packed = new byte[38 * 300];
                    for (int y = 0; y < 300; y++) {
                        for (int x = 0; x < 300; x++) {
                            int idx = y * 300 + x;
                            double oldP = lum[idx];
                            double newP = oldP < 128.0 ? 0.0 : 255.0;
                            if (newP < 128.0) packed[y * 38 + (x >> 3)] |= (byte)(1 << (7 - (x & 7)));
                            double err = (oldP - newP) * 0.90;
                            if (x + 1 < 300) lum[idx + 1] += err * 7.0 / 16.0;
                            if (y + 1 < 300) {
                                if (x > 0) lum[(y + 1) * 300 + x - 1] += err * 3.0 / 16.0;
                                lum[(y + 1) * 300 + x] += err * 5.0 / 16.0;
                                if (x + 1 < 300) lum[(y + 1) * 300 + x + 1] += err * 1.0 / 16.0;
                            }
                        }
                    }
                    File.WriteAllBytes(outPath, packed);
                }
                string rgbPath = Path.Combine(Path.GetDirectoryName(outPath), "art_cur_rgb96.bin");
                using (var thumb = new Bitmap(96, 96, PixelFormat.Format32bppRgb)) {
                    using (var tg = Graphics.FromImage(thumb)) {
                        tg.InterpolationMode = InterpolationMode.HighQualityBicubic;
                        tg.PixelOffsetMode = PixelOffsetMode.HighQuality;
                        tg.Clear(Color.Black);
                        tg.DrawImage(src, new Rectangle(0, 0, 96, 96), new Rectangle(sx, sy, crop, crop), GraphicsUnit.Pixel);
                    }
                    var tbd = thumb.LockBits(new Rectangle(0, 0, 96, 96), ImageLockMode.ReadOnly, PixelFormat.Format32bppRgb);
                    try {
                        var tpx = new byte[tbd.Stride * 96];
                        Marshal.Copy(tbd.Scan0, tpx, 0, tpx.Length);
                        var out565 = new byte[96 * 96 * 2];
                        int k = 0;
                        for (int y = 0; y < 96; y++) {
                            int row = y * tbd.Stride;
                            for (int x = 0; x < 96; x++) {
                                int i = row + x * 4;
                                int b = tpx[i], g = tpx[i + 1], r = tpx[i + 2];
                                ushort c = (ushort)(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3));
                                out565[k++] = (byte)(c & 0xFF);
                                out565[k++] = (byte)((c >> 8) & 0xFF);
                            }
                        }
                        File.WriteAllBytes(rgbPath, out565);
                    } finally {
                        thumb.UnlockBits(tbd);
                    }
                }
                return true;
            }
        } catch { return false; }
    }
}
"@ -ReferencedAssemblies System.Drawing,System.Windows.Forms

$asTaskGen = ([System.WindowsRuntimeSystemExtensions].GetMethods() | Where-Object {
    $_.Name -eq 'AsTask' -and $_.GetParameters().Count -eq 1 -and $_.GetParameters()[0].ParameterType.Name -eq 'IAsyncOperation`1'
})[0]
function AwaitOp($op, [Type]$t) {
    $m = $asTaskGen.MakeGenericMethod($t)
    $task = $m.Invoke($null, @($op))
    if (-not $task.Wait(3000)) { return $null }
    return $task.Result
}
[Windows.Graphics.Imaging.BitmapDecoder,Windows.Graphics.Imaging,ContentType=WindowsRuntime] | Out-Null
[Windows.Graphics.Imaging.BitmapPixelFormat,Windows.Graphics.Imaging,ContentType=WindowsRuntime] | Out-Null
[Windows.Graphics.Imaging.BitmapAlphaMode,Windows.Graphics.Imaging,ContentType=WindowsRuntime] | Out-Null
[Windows.Graphics.Imaging.ExifOrientationMode,Windows.Graphics.Imaging,ContentType=WindowsRuntime] | Out-Null
[Windows.Graphics.Imaging.ColorManagementMode,Windows.Graphics.Imaging,ContentType=WindowsRuntime] | Out-Null
[Windows.Graphics.Imaging.PixelDataProvider,Windows.Graphics.Imaging,ContentType=WindowsRuntime] | Out-Null
[Windows.Graphics.Imaging.BitmapTransform,Windows.Graphics.Imaging,ContentType=WindowsRuntime] | Out-Null

$smtcMgr = AwaitOp ([Windows.Media.Control.GlobalSystemMediaTransportControlsSessionManager,Windows.Media.Control,ContentType=WindowsRuntime]::RequestAsync()) ([Windows.Media.Control.GlobalSystemMediaTransportControlsSessionManager,Windows.Media.Control,ContentType=WindowsRuntime])
$unl = [Windows.UI.Notifications.Management.UserNotificationListener,Windows.UI.Notifications.Management,ContentType=WindowsRuntime]::Current

function CleanStr([string]$s) { if (-not $s) { return '' } return ($s -replace "[\t\r\n]+", ' ').Trim() }

function PrettyApp([string]$id) {
    if (-not $id) { return '' }
    $l = $id.ToLowerInvariant()
    if ($l -match 'brave')   { return 'Brave' }
    if ($l -match 'chrome')  { return 'Chrome' }
    if ($l -match 'msedge|edge') { return 'Edge' }
    if ($l -match 'firefox') { return 'Firefox' }
    if ($l -match 'opera')   { return 'Opera' }
    if ($l -match 'spotify') { return 'Spotify' }
    if ($l -match 'vlc')     { return 'VLC' }
    if ($l -match 'itunes|apple.*music') { return 'Apple Music' }
    if ($l -match 'tidal')   { return 'Tidal' }
    if ($l -match 'youtube') { return 'YouTube' }
    if ($l -match 'zune|mediaplayer') { return 'Media' }
    return (CleanStr ($id -replace '\.exe$', ''))
}

function Get-BestSession {
    if (-not $smtcMgr) { return $null }
    try {
        $all = $smtcMgr.GetSessions()
        if ($all) {
            # 1. Actively playing session wins over stale/paused browser or Spotify sessions
            foreach ($s in $all) {
                try {
                    if ([int]$s.GetPlaybackInfo().PlaybackStatus -eq 4) { return $s }
                } catch {}
            }
        }
        $cur = $smtcMgr.GetCurrentSession()
        if ($cur) { return $cur }
        if ($all) {
            foreach ($s in $all) {
                try {
                    $st = [int]$s.GetPlaybackInfo().PlaybackStatus
                    if ($st -eq 5) { return $s }
                } catch {}
            }
        }
    } catch {}
    return $null
}

function Decode-ThumbWinRT($strm, [string]$outFile) {
    try {
        $dec = AwaitOp ([Windows.Graphics.Imaging.BitmapDecoder]::CreateAsync($strm)) ([Windows.Graphics.Imaging.BitmapDecoder])
        if (-not $dec) { return $false }
        $sw = [int]$dec.PixelWidth; $sh = [int]$dec.PixelHeight
        if ($sw -le 0 -or $sh -le 0) { return $false }
        $tr = New-Object Windows.Graphics.Imaging.BitmapTransform
        $maxSide = 480
        if ($sw -gt $maxSide -or $sh -gt $maxSide) {
            $scale = [double]$maxSide / [double]([Math]::Max($sw, $sh))
            $tr.ScaledWidth = [uint32][Math]::Max(1, [int]([Math]::Round($sw * $scale)))
            $tr.ScaledHeight = [uint32][Math]::Max(1, [int]([Math]::Round($sh * $scale)))
            $sw = [int]$tr.ScaledWidth; $sh = [int]$tr.ScaledHeight
        }
        $pd = AwaitOp ($dec.GetPixelDataAsync(
            [Windows.Graphics.Imaging.BitmapPixelFormat]::Bgra8,
            [Windows.Graphics.Imaging.BitmapAlphaMode]::Ignore,
            $tr,
            [Windows.Graphics.Imaging.ExifOrientationMode]::RespectExifOrientation,
            [Windows.Graphics.Imaging.ColorManagementMode]::DoNotColorManage
        )) ([Windows.Graphics.Imaging.PixelDataProvider])
        if (-not $pd) { return $false }
        $px = $pd.DetachPixelData()
        if (-not $px -or $px.Length -lt ($sw * $sh * 4)) { return $false }
        return [Kt3Win]::DitherFromBgra($px, $sw, $sh, $outFile)
    } catch { return $false }
}

function Invoke-UiaCallBtn([string[]]$names) {
    try {
        $root = [System.Windows.Automation.AutomationElement]::RootElement
        $wins = $root.FindAll([System.Windows.Automation.TreeScope]::Children, [System.Windows.Automation.Condition]::TrueCondition)
        foreach ($w in $wins) {
            $nm = $w.Current.Name
            if (-not $nm) { continue }
            if ($nm -match 'Teams|Discord|WhatsApp|Call|Meet|Zoom|Edge|Chrome') {
                $cond = New-Object System.Windows.Automation.PropertyCondition([System.Windows.Automation.AutomationElement]::ControlTypeProperty, [System.Windows.Automation.ControlType]::Button)
                $btns = $w.FindAll([System.Windows.Automation.TreeScope]::Descendants, $cond)
                foreach ($b in $btns) {
                    $bn = $b.Current.Name
                    if (-not $bn) { continue }
                    foreach ($pat in $names) {
                        if ($bn -match $pat) {
                            $p = $null
                            if ($b.TryGetCurrentPattern([System.Windows.Automation.InvokePattern]::Pattern, [ref]$p)) {
                                $p.Invoke()
                                return $true
                            }
                        }
                    }
                }
            }
        }
    } catch {}
    return $false
}

function Run-Cmd([string]$line) {
    $p = $line -split '\|'
    $kind = $p[0]; $arg1 = if ($p.Count -gt 1) { $p[1] } else { '' }; $arg2 = if ($p.Count -gt 2) { $p[2] } else { '' }
    if ($kind -eq 'MEDIA') {
        $sess = Get-BestSession
        if ($arg1 -eq 'playpause') { if ($sess) { $null = $sess.TryTogglePlayPauseAsync() } else { [Kt3Win]::TapVk(0xB3) } }
        elseif ($arg1 -eq 'next') { if ($sess) { $null = $sess.TrySkipNextAsync() } else { [Kt3Win]::TapVk(0xB0) } }
        elseif ($arg1 -eq 'previous') { if ($sess) { $null = $sess.TrySkipPreviousAsync() } else { [Kt3Win]::TapVk(0xB1) } }
        elseif ($arg1 -eq 'seek') {
            if ($sess) { $ticks = [int64]([double]$arg2 * 10000000); $null = $sess.TryChangePlaybackPositionAsync($ticks) }
        }
        elseif ($arg1 -eq 'volume') { [Kt3Win]::SetVol([int]$arg2) }
        elseif ($arg1 -eq 'mute') { [Kt3Win]::SetMute(0, -not [Kt3Win]::GetMute(0)) }
    } elseif ($kind -eq 'NOTIF') {
        if ($arg1 -eq 'dismiss' -and $unl) {
            try { $unl.RemoveNotification([uint32]$arg2) } catch {}
        } elseif ($arg1 -eq 'clear' -and $unl) {
            try { $unl.ClearNotifications() } catch {}
        }
    } elseif ($kind -eq 'CALL') {
        if ($arg2 -and $unl) { try { $unl.RemoveNotification([uint32]$arg2) } catch {} }
        if ($arg2) { $null = $script:dismissedCalls.Add($arg2) }
        if ($arg1 -eq 'accept') {
            if (-not (Invoke-UiaCallBtn @('(?i)^(accept|answer|join|pick up)'))) {
                [Kt3Win]::Chord(0x11, 0x10, 0x41) # Ctrl+Shift+A (Teams audio accept)
            }
        } elseif ($arg1 -eq 'decline') {
            if (-not (Invoke-UiaCallBtn @('(?i)^(decline|reject|dismiss|ignore|hang up|leave|end call)'))) {
                [Kt3Win]::Chord(0x11, 0x10, 0x44) # Ctrl+Shift+D (Teams decline)
            }
        } elseif ($arg1 -eq 'hangup') {
            if (-not (Invoke-UiaCallBtn @('(?i)^(leave|hang up|end call|disconnect)'))) {
                [Kt3Win]::Chord(0x11, 0x10, 0x48) # Ctrl+Shift+H (Teams hangup)
            }
        } elseif ($arg1 -eq 'mic_mute') {
            [Kt3Win]::SetMute(1, -not [Kt3Win]::GetMute(1))
        }
    } elseif ($kind -eq 'DECK') {
        if ($arg1 -eq 'mic_mute') { [Kt3Win]::SetMute(1, -not [Kt3Win]::GetMute(1)) }
        elseif ($arg1 -eq 'spk_mute') { [Kt3Win]::SetMute(0, -not [Kt3Win]::GetMute(0)) }
        elseif ($arg1 -eq 'lock') { $null = [Kt3Win]::LockWorkStation() }
        elseif ($arg1 -eq 'sleep_display') { [Kt3Win]::DisplaySleep() }
        elseif ($arg1 -eq 'open_url' -and $arg2) { Start-Process $arg2 }
        elseif ($arg1 -eq 'brightness') {
            try {
                $lvl = [Math]::Max(0, [Math]::Min(100, [int]$arg2))
                $bm = Get-CimInstance -Namespace root/wmi -ClassName WmiMonitorBrightnessMethods -ErrorAction SilentlyContinue | Select-Object -First 1
                if ($bm) { $null = $bm.WmiSetBrightness(1, $lvl); $script:lastBr = -2 }
            } catch {}
        }
        elseif ($arg1 -eq 'shortcut') {
            switch ($arg2) {
                'taskmgr' { [Kt3Win]::Chord(0x11, 0x10, 0x1B) }
                'snip'    { [Kt3Win]::Chord(0x5B, 0x10, 0x53) }
                'desktop' { [Kt3Win]::Chord(0x5B, 0x00, 0x44) }
                'alttab'  { [Kt3Win]::Chord(0x12, 0x00, 0x09) }
                'close'   { [Kt3Win]::Chord(0x12, 0x00, 0x73) }
            }
        }
        elseif ($arg1 -eq 'focus') {
            try {
                $bm = Get-CimInstance -Namespace root/wmi -ClassName WmiMonitorBrightnessMethods -ErrorAction SilentlyContinue | Select-Object -First 1
                if ($bm) { $null = $bm.WmiSetBrightness(1, 25); $script:lastBr = -2 }
                [Kt3Win]::SetMute(1, $true)
            } catch {}
        }
        elseif ($arg1 -eq 'audio') {
            $nm = [Kt3Win]::NextAudio()
            if ($nm) { [Console]::Out.WriteLine("AUD`t" + (CleanStr $nm)) }
        }
        elseif ($arg1 -eq 'power') {
            if ($script:plans.Count -gt 0) {
                $script:planIdx = ($script:planIdx + 1) % $script:plans.Count
                $pl = $script:plans[$script:planIdx]
                try { & powercfg /setactive $pl.guid | Out-Null } catch {}
                [Console]::Out.WriteLine("PWR`t" + (CleanStr $pl.name))
            }
        }
        elseif ($arg1 -eq 'launch') {
            switch ($arg2) {
                'teams'    { Start-Process 'ms-teams:' }
                'discord'  { Start-Process 'discord:' }
                'whatsapp' { Start-Process 'whatsapp:' }
                'browser'  { Start-Process 'msedge.exe' }
                'spotify'  { Start-Process 'spotify:' }
                'terminal' { Start-Process 'wt.exe' }
            }
        }
    }
}

[Kt3In]::Start()
[Kt3Clip]::Start((Join-Path $CacheDir 'pin_cur.bin'))
$script:plans = @()
try {
    $out = & powercfg /list 2>$null
    foreach ($ln in $out) {
        if ($ln -match '([0-9a-fA-F]{8}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{12})\s+\((.+)\)') {
            $script:plans += [pscustomobject]@{ guid = $matches[1]; name = $matches[2].Trim() }
        }
    }
    $act = (& powercfg /getactivescheme 2>$null | Out-String)
    $script:planIdx = 0
    if ($act -match '([0-9a-fA-F]{8}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{12})') {
        $ag = $matches[1]
        for ($i = 0; $i -lt $script:plans.Count; $i++) { if ($script:plans[$i].guid -eq $ag) { $script:planIdx = $i } }
    }
    if ($script:plans.Count -gt 0) { [Console]::Out.WriteLine("PWR`t" + (CleanStr $script:plans[$script:planIdx].name)) }
} catch {}
$audName = ''
try { $audName = [Kt3Win]::RefreshAudio() } catch {}
if ($audName) { [Console]::Out.WriteLine("AUD`t" + (CleanStr $audName)) }
$script:lastLock = -1
$script:lastClipSeq = 0
$script:lastClipImg = 0
$script:dismissedCalls = New-Object 'System.Collections.Generic.HashSet[string]'
$lastArtKey = ''
$artOk = $false
$artTries = 0
$artRev = 0
$lastMediaSig = ''
$lastNotifSig = ''
$script:lastBr = -1
$artFile = Join-Path $CacheDir 'art_cur.bin'
$artRgbFile = Join-Path $CacheDir 'art_cur_rgb96.bin'
$tick = 0

while ($true) {
    while ($true) {
        $cmd = [Kt3In]::Next()
        if ($null -eq $cmd) { break }
        if ($cmd -eq '__EOF__') { exit 0 }
        if ($cmd.Trim().Length -gt 0) { Run-Cmd $cmd.Trim() }
    }

    $vol = [Kt3Win]::GetVol()
    $spkM = if ([Kt3Win]::GetMute(0)) { 1 } else { 0 }
    $micM = if ([Kt3Win]::GetMute(1)) { 1 } else { 0 }

    $mState = 'stopped'; $mTitle = ''; $mArtist = ''; $mAlbum = ''; $mApp = ''; $mPos = 0; $mDur = 0; $artId = ''
    if ($smtcMgr) {
        $sess = Get-BestSession
        if ($sess) {
            try {
                $pb = $sess.GetPlaybackInfo()
                $st = [int]$pb.PlaybackStatus
                $mState = if ($st -eq 4) { 'playing' } elseif ($st -eq 5) { 'paused' } else { 'stopped' }
                $tl = $sess.GetTimelineProperties()
                $mPos = [int][Math]::Max(0, $tl.Position.TotalSeconds)
                $mDur = [int][Math]::Max(0, $tl.EndTime.TotalSeconds)
            } catch {
                $mState = 'stopped'; $mPos = 0; $mDur = 0
            }
            $mApp = PrettyApp ($sess.SourceAppUserModelId)
            $props = $null
            try { $props = AwaitOp ($sess.TryGetMediaPropertiesAsync()) ([Windows.Media.Control.GlobalSystemMediaTransportControlsSessionMediaProperties,Windows.Media.Control,ContentType=WindowsRuntime]) } catch {}
            if ($props) {
                $mTitle = CleanStr $props.Title
                $mArtist = CleanStr $props.Artist
                $mAlbum = CleanStr $props.AlbumTitle
                if (-not $mArtist -and $mAlbum) { $mArtist = $mAlbum }
                $artKey = "$mApp|$mTitle|$mArtist|$mAlbum"
                if ($artKey -ne $lastArtKey) {
                    $lastArtKey = $artKey
                    $artOk = $false
                    $artTries = 0
                    $artRecheckPending = $true
                    $lastArtHash = ''
                    if (-not $mTitle -and (Test-Path $artFile)) { Remove-Item $artFile -Force; if (Test-Path $artRgbFile) { Remove-Item $artRgbFile -Force }; $artRev++ }
                }
                # Brave/YouTube often updates Title 1-2s BEFORE Thumbnail; re-check once after initial lock!
                $doArt = ((-not $artOk -and $artTries -lt 10) -or ($artOk -and $artRecheckPending -and $artTries -ge 2)) -and $mTitle
                if ($artOk -and $artRecheckPending) { $artTries++ }
                if ($doArt) {
                    if (-not $artOk) { $artTries++ }
                    if ($artOk -and $artRecheckPending) { $artRecheckPending = $false }
                    if ($props.Thumbnail) {
                        try {
                            $strm = AwaitOp ($props.Thumbnail.OpenReadAsync()) ([Windows.Storage.Streams.IRandomAccessStreamWithContentType,Windows.Storage.Streams,ContentType=WindowsRuntime])
                            if ($strm) {
                                $artTmp = "$artFile.tmp"
                                $rgbTmp = "$artRgbFile.tmp"
                                # 1. WinRT BitmapDecoder handles WebP/AVIF/JPEG/PNG/BMP/GIF (fixes Brave YouTube!)
                                if (Decode-ThumbWinRT $strm $artTmp) {
                                    $newRgbTmp = Join-Path (Split-Path $artFile -Parent) 'art_cur_rgb96.bin'
                                    if (Test-Path $artTmp) { Move-Item -Force $artTmp $artFile }
                                    $hNow = ''
                                    try { if (Test-Path $artFile) { $hNow = (Get-FileHash -Algorithm MD5 $artFile).Hash } } catch {}
                                    if ($hNow -and $hNow -ne $lastArtHash) {
                                        $lastArtHash = $hNow
                                        $artRev++
                                    }
                                    $artOk = $true
                                } else {
                                    # 2. Fallback to GDI+ byte buffer decode (bounded 8 MB read)
                                    $strm.Seek(0)
                                    $inStrm = $strm.GetInputStreamAt(0)
                                    $netStream = [System.IO.WindowsRuntimeStreamExtensions]::AsStreamForRead($inStrm)
                                    $mem = New-Object System.IO.MemoryStream
                                    $chunk = New-Object byte[] 65536
                                    $total = 0
                                    while ($total -lt 8388608) {
                                        $rn = $netStream.Read($chunk, 0, $chunk.Length)
                                        if ($rn -le 0) { break }
                                        $mem.Write($chunk, 0, $rn)
                                        $total += $rn
                                    }
                                    $netStream.Dispose()
                                    try { $inStrm.Dispose() } catch {}
                                    $buf = $mem.ToArray()
                                    $mem.Dispose()
                                    if ($buf.Length -gt 0 -and $buf.Length -lt 8388608 -and [Kt3Win]::Dither300($buf, $artTmp)) {
                                        if (Test-Path $artTmp) { Move-Item -Force $artTmp $artFile }
                                        $hNow = ''
                                        try { if (Test-Path $artFile) { $hNow = (Get-FileHash -Algorithm MD5 $artFile).Hash } } catch {}
                                        if ($hNow -and $hNow -ne $lastArtHash) {
                                            $lastArtHash = $hNow
                                            $artRev++
                                        }
                                        $artOk = $true
                                    }
                                }
                                try { $strm.Dispose() } catch {}
                            }
                        } catch {}
                    }
                    if (-not $artOk -and $artTries -eq 1 -and (Test-Path $artFile)) { Remove-Item $artFile -Force; if (Test-Path $artRgbFile) { Remove-Item $artRgbFile -Force } }
                }
                if ((Test-Path $artFile) -and (Test-Path $artRgbFile) -and $mTitle) { $artId = 'cur' }
            }
        }
    }
    if (-not $mTitle) {
        if ($lastArtKey -ne '') { $lastArtKey = ''; $artOk = $false; $artTries = 0 }
        if (Test-Path $artFile) { Remove-Item $artFile -Force; if (Test-Path $artRgbFile) { Remove-Item $artRgbFile -Force }; $artRev++ }
    }

    $mSig = "$mState|$mTitle|$mArtist|$mAlbum|$mApp|$vol|$spkM|$micM|$artId|$artRev"
    if ($mSig -ne $lastMediaSig -or ($tick % 2 -eq 0)) {
        $lastMediaSig = $mSig
        [Console]::Out.WriteLine(("MEDIA`t{0}`t{1}`t{2}`t{3}`t{4}`t{5}`t{6}`t{7}`t{8}`t{9}`t{10}`t{11}" -f $mState,$mTitle,$mArtist,$mAlbum,$mApp,$mPos,$mDur,$vol,$spkM,$micM,$artId,$artRev))
    }

    if ($unl -and ($tick % 2 -eq 0)) {
        try {
            $notifs = AwaitOp ($unl.GetNotificationsAsync([Windows.UI.Notifications.NotificationKinds,Windows.UI.Notifications,ContentType=WindowsRuntime]::Toast)) ([System.Collections.Generic.IReadOnlyList[Windows.UI.Notifications.UserNotification]])
            $rows = New-Object System.Collections.Generic.List[string]
            $callLine = 'CALL_CLEAR'
            $nowUtc = [DateTimeOffset]::UtcNow
            $cnt = 0
            foreach ($n in ($notifs | Sort-Object CreationTime -Descending)) {
                if ($cnt -ge 16) { break }
                $app = CleanStr $n.AppInfo.DisplayInfo.DisplayName
                $t = ''; $b = ''
                $vis = $n.Notification.Visual
                $bd = if ($vis) { $vis.GetBinding('ToastGeneric') } else { $null }
                if ($bd) {
                    $tx = $bd.GetTextElements()
                    if ($tx.Count -ge 1) { $t = CleanStr $tx[0].Text }
                    if ($tx.Count -ge 2) { $b = CleanStr $tx[1].Text }
                }
                if (-not $t -and -not $b) { continue }
                $mins = [int][Math]::Max(0, ($nowUtc - $n.CreationTime).TotalMinutes)
                $age = if ($mins -lt 60) { "${mins}m" } elseif ($mins -lt 1440) { "$([int]($mins/60))h" } else { "$([int]($mins/1440))d" }
                $combo = "$t $b"
                $isCall = (-not $script:dismissedCalls.Contains([string]$n.Id)) -and ($mins -le 2) -and ($combo -match '(?i)(is calling|incoming call|incoming video|ringing|started a call|audio call|video call|wants to talk)')
                if ($isCall -and $callLine -eq 'CALL_CLEAR') {
                    $caller = if ($t) { $t } else { $app }
                    $callLine = ("CALL`t{0}`t{1}`t{2}`tringing" -f $n.Id,$app,$caller)
                }
                $isC = if ($isCall) { 1 } else { 0 }
                $rows.Add(("N`t{0}`t{1}`t{2}`t{3}`t{4}`t{5}" -f $n.Id,$app,$t,$b,$age,$isC))
                $cnt++
            }
            $nSig = $callLine + '||' + ($rows -join '|')
            if ($nSig -ne $lastNotifSig) {
                $lastNotifSig = $nSig
                [Console]::Out.WriteLine($callLine)
                [Console]::Out.WriteLine('NOTIF_BEGIN')
                foreach ($r in $rows) { [Console]::Out.WriteLine($r) }
                [Console]::Out.WriteLine('NOTIF_END')
            }
        } catch {}
    }

    if ($script:lastBr -eq -2 -or ($tick % 4 -eq 0)) {
        try {
            $b = Get-CimInstance -Namespace root/wmi -ClassName WmiMonitorBrightness -ErrorAction SilentlyContinue | Select-Object -First 1
            if ($b -and $null -ne $b.CurrentBrightness) {
                $curBr = [int]$b.CurrentBrightness
                if ($curBr -ne $script:lastBr) {
                    $script:lastBr = $curBr
                    [Console]::Out.WriteLine("BRIGHT`t$curBr")
                }
            }
        } catch {}
    }

    try {
        $lk = [Kt3Win]::GetDesktopLocked()
        $lkv = if ($lk) { 1 } else { 0 }
        if ($lkv -ne $script:lastLock) {
            $script:lastLock = $lkv
            [Console]::Out.WriteLine("LOCK`t$lkv")
        }
    } catch {}

    try {
        $cs = [Kt3Clip]::TextSeq
        if ($cs -ne $script:lastClipSeq) {
            $script:lastClipSeq = $cs
            $ct = CleanStr ([Kt3Clip]::LastText)
            if ($ct.Length -gt 110) { $ct = $ct.Substring(0, 110) }
            if ($ct) { [Console]::Out.WriteLine("CLIP`t$ct") }
        }
        $ci = [Kt3Clip]::ImgSeq
        if ($ci -ne $script:lastClipImg) {
            $script:lastClipImg = $ci
            [Console]::Out.WriteLine("CLIPIMG`t$ci")
        }
    } catch {}

    $tick++
    Start-Sleep -Milliseconds 500
}
"##;

/// Append only up to the remaining byte budget so one log can never exceed `cap`.
fn capped_append(file: &mut File, written: &mut u64, cap: u64, data: &[u8]) {
    if *written >= cap || data.is_empty() { return; }
    let room = (cap - *written) as usize;
    let n = data.len().min(room);
    if file.write_all(&data[..n]).is_ok() {
        *written += n as u64;
    }
}

fn bridge_stderr_path(cache_dir: &Path) -> PathBuf {
    cache_dir.join("bridge-stderr.log")
}

fn open_bridge_stderr_log(cache_dir: &Path) -> Option<(File, u64)> {
    let _ = std::fs::create_dir_all(cache_dir);
    let path = bridge_stderr_path(cache_dir);
    let mut written = std::fs::metadata(&path).map(|m| m.len()).unwrap_or(0);
    if written >= BRIDGE_STDERR_CAP {
        let prev = cache_dir.join("bridge-stderr.prev.log");
        let _ = std::fs::remove_file(&prev);
        let _ = std::fs::rename(&path, &prev);
        written = 0;
    }
    let file = OpenOptions::new().create(true).append(true).open(&path).ok()?;
    Some((file, written))
}

/// Drain the PowerShell bridge's stderr on its own thread into a bounded log.
/// Draining is unconditional so a chatty child can never block on a full pipe.
fn spawn_bridge_stderr_logger(mut stderr: ChildStderr, cache_dir: &Path) {
    let opened = open_bridge_stderr_log(cache_dir);
    thread::spawn(move || {
        let mut reader = BufReader::new(&mut stderr);
        let mut buf = [0u8; 4096];
        if let Some((mut file, mut written)) = opened {
            loop {
                match reader.read(&mut buf) {
                    Ok(0) | Err(_) => break,
                    Ok(n) => capped_append(&mut file, &mut written, BRIDGE_STDERR_CAP, &buf[..n]),
                }
            }
            let _ = file.flush();
        } else {
            // Log could not be opened: keep draining and discard.
            while matches!(reader.read(&mut buf), Ok(n) if n > 0) {}
        }
    });
}

impl WinBridge {
    pub fn start(cache_dir: PathBuf) -> Arc<Self> {
        let bridge = Arc::new(WinBridge {
            live: Arc::new(Mutex::new(WinLiveState::default())),
            stdin: Mutex::new(None),
        });
        #[cfg(windows)]
        {
            let b = bridge.clone();
            thread::spawn(move || b.supervisor(cache_dir));
        }
        bridge
    }

    pub fn send(&self, cmd: &str) {
        if let Ok(mut g) = self.stdin.lock() {
            if let Some(ref mut si) = *g {
                let _ = writeln!(si, "{}", cmd);
                let _ = si.flush();
            }
        }
    }

    #[cfg(windows)]
    fn supervisor(&self, cache_dir: PathBuf) {
        use std::os::windows::process::CommandExt;
        let _ = std::fs::create_dir_all(&cache_dir);
        let script_path = cache_dir.join("win_bridge.ps1");
        let art_path = cache_dir.join("art_cur.bin");
        let art_rgb_path = cache_dir.join("art_cur_rgb96.bin");
        let _ = std::fs::write(&script_path, BRIDGE_PS1);
        loop {
            let mut cmd = Command::new("powershell");
            cmd.args([
                "-NoProfile", "-ExecutionPolicy", "Bypass",
                "-File", script_path.to_str().unwrap_or("win_bridge.ps1"),
                cache_dir.to_str().unwrap_or("."),
            ])
            .stdin(Stdio::piped())
            .stdout(Stdio::piped())
            .stderr(Stdio::piped())
            .creation_flags(0x08000000);

            match cmd.spawn() {
                Ok(mut child) => {
                    if let Some(se) = child.stderr.take() {
                        spawn_bridge_stderr_logger(se, &cache_dir);
                    }
                    *self.stdin.lock().unwrap() = child.stdin.take();
                    if let Some(stdout) = child.stdout.take() {
                        let reader = BufReader::new(stdout);
                        let mut collecting = false;
                        let mut nb: Vec<WinNotif> = Vec::new();
                        for line in reader.lines().map_while(Result::ok) {
                            if line == "NOTIF_BEGIN" { collecting = true; nb.clear(); continue; }
                            if line == "NOTIF_END" {
                                collecting = false;
                                let mut g = self.live.lock().unwrap();
                                g.notifs = nb.clone();
                                continue;
                            }
                            if collecting {
                                let f: Vec<&str> = line.split('\t').collect();
                                if f.len() >= 7 && f[0] == "N" {
                                    nb.push(WinNotif {
                                        id: f[1].into(),
                                        app: f[2].into(),
                                        title: f[3].into(),
                                        body: f[4].into(),
                                        age: f[5].into(),
                                        is_call: f[6] == "1",
                                    });
                                }
                                continue;
                            }
                            if line == "CALL_CLEAR" {
                                let mut g = self.live.lock().unwrap();
                                g.call = CallState::default();
                                continue;
                            }
                            let f: Vec<&str> = line.split('\t').collect();
                            if f.first().copied() == Some("BRIGHT") && f.len() >= 2 {
                                if let Ok(br) = f[1].trim().parse::<i32>() {
                                    self.live.lock().unwrap().brightness = br.clamp(0, 100);
                                }
                                continue;
                            }
                            if f.first().copied() == Some("PWR") && f.len() >= 2 {
                                self.live.lock().unwrap().power_plan = clean_field(f[1]);
                                continue;
                            }
                            if f.first().copied() == Some("AUD") && f.len() >= 2 {
                                self.live.lock().unwrap().audio_dev = clean_field(f[1]);
                                continue;
                            }
                            if f.first().copied() == Some("LOCK") && f.len() >= 2 {
                                self.live.lock().unwrap().locked = f[1].trim() == "1";
                                continue;
                            }
                            if f.first().copied() == Some("CLIP") {
                                let txt = clean_field(f.get(1).copied().unwrap_or(""));
                                if !txt.is_empty() {
                                    let mut g = self.live.lock().unwrap();
                                    g.clips.retain(|c| c != &txt);
                                    g.clips.insert(0, txt);
                                    g.clips.truncate(4);
                                }
                                continue;
                            }
                            if f.first().copied() == Some("CLIPIMG") {
                                let rev: i64 = f.get(1).and_then(|v| v.trim().parse().ok()).unwrap_or(0);
                                if let Ok(b) = std::fs::read(cache_dir.join("pin_cur.bin")) {
                                    if b.len() == 60 * 300 {
                                        let mut g = self.live.lock().unwrap();
                                        g.clip_img = b;
                                        g.clip_img_rev = rev;
                                    }
                                }
                                continue;
                            }
                            if f.first().copied() == Some("CALL") && f.len() >= 5 {
                                let mut g = self.live.lock().unwrap();
                                g.call = CallState {
                                    active: true,
                                    id: f[1].into(),
                                    app: f[2].into(),
                                    caller: f[3].into(),
                                    status: f[4].into(),
                                };
                            } else if f.first().copied() == Some("MEDIA") && f.len() >= 13 {
                                let new_art_rev: i64 = f[12].parse().unwrap_or(0);
                                let art_id = clean_field(f[11]);
                                let new_pos: i32 = f[6].parse().unwrap_or(0);
                                let new_dur: i32 = f[7].parse().unwrap_or(0);
                                let new_vol: i32 = f[8].parse().unwrap_or(50);
                                let spk_m = f[9] == "1";
                                let mic_m = f[10] == "1";
                                let mut bytes_opt: Option<Vec<u8>> = None;
                                let mut rgb_opt: Option<Vec<u8>> = None;
                                let (need_art_read, need_rgb_read) = {
                                    let g = self.live.lock().unwrap();
                                    let stale = art_id == "cur" && (g.media.art_id != art_id || g.media.art_rev != new_art_rev);
                                    (
                                        art_id == "cur" && (stale || g.media.art_bytes.len() != 38 * 300),
                                        art_id == "cur" && (stale || g.media.art_rgb96.len() != 96 * 96 * 2),
                                    )
                                };
                                if need_art_read {
                                    if let Ok(b) = std::fs::read(&art_path) {
                                        if b.len() == 38 * 300 { bytes_opt = Some(b); }
                                    }
                                }
                                if need_rgb_read {
                                    if let Ok(b) = std::fs::read(&art_rgb_path) {
                                        if b.len() == 96 * 96 * 2 { rgb_opt = Some(b); }
                                    }
                                }
                                let mut g = self.live.lock().unwrap();
                                let changed_meta = g.media.state != f[1]
                                    || g.media.title != f[2]
                                    || g.media.artist != f[3]
                                    || g.media.album != f[4]
                                    || g.media.app != f[5]
                                    || g.media.vol != new_vol
                                    || g.media.spk_muted != spk_m
                                    || g.media.mic_muted != mic_m
                                    || g.media.art_id != art_id
                                    || g.media.art_rev != new_art_rev
                                    || (g.media.pos - new_pos).abs() >= 3
                                    || g.media.dur != new_dur;
                                g.media.state = f[1].into();
                                g.media.title = f[2].into();
                                g.media.artist = f[3].into();
                                g.media.album = f[4].into();
                                g.media.app = f[5].into();
                                g.media.pos = new_pos;
                                g.media.dur = new_dur;
                                g.media.vol = new_vol;
                                g.media.spk_muted = spk_m;
                                g.media.mic_muted = mic_m;
                                if art_id.is_empty() {
                                    g.media.art_id.clear();
                                    g.media.art_rev = new_art_rev;
                                    g.media.art_bytes.clear();
                                    g.media.art_rgb96.clear();
                                } else {
                                    let got_rgb = rgb_opt.is_some() || g.media.art_rgb96.len() == 96 * 96 * 2;
                                    if let Some(b) = bytes_opt { g.media.art_bytes = b; }
                                    if let Some(b) = rgb_opt { g.media.art_rgb96 = b; }
                                    // Only bump art_id/art_rev once RGB96 actually loaded (never lock stale art!)
                                    if got_rgb {
                                        g.media.art_id = art_id.clone();
                                        g.media.art_rev = new_art_rev;
                                    }
                                }
                                g.media.sample_epoch_ms = now_ms();
                                if g.media.rev == 0 || changed_meta {
                                    g.media.rev += 1;
                                }
                            }
                        }
                    }
                    let _ = child.wait();
                }
                Err(_) => {}
            }
            *self.stdin.lock().unwrap() = None;
            thread::sleep(Duration::from_secs(3));
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn capped_append_never_exceeds_cap() {
        let path = std::env::temp_dir().join(format!("kt3hub-capped-{}-{}.log", std::process::id(), now_ms()));
        let mut file = OpenOptions::new().create(true).write(true).truncate(true).open(&path).unwrap();
        let mut written = 0u64;
        capped_append(&mut file, &mut written, 10, b"123456");
        capped_append(&mut file, &mut written, 10, b"7890XYZ");
        capped_append(&mut file, &mut written, 10, b"ignored");
        file.flush().unwrap();
        assert_eq!(written, 10);
        assert_eq!(std::fs::read(&path).unwrap(), b"1234567890");
        let _ = std::fs::remove_file(&path);
    }
}
