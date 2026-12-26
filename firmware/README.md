# CYD Desk

Desk companion firmware for the **Sunton CYD `ESP32-3248S035R`** (3.5" `480×320` ST7796 + XPT2046 resistive touch, 4 MB flash, no PSRAM) with a custom Rust PC companion (`pc-hub`).

No LVGL, no webview, no router required. It runs pinned dual-core FreeRTOS tasks with direct `TFT_eSPI` drawing, 4-bit anti-aliased `Plus Jakarta Sans` fonts baked into PROGMEM (`0 B` RAM), and streams live data over USB-Serial (with Wi-Fi STA + SoftAP fallback).

## Screenshots

Rendered directly from `src/ui/glass_gfx.cpp`, `src/ui/ui_screens.cpp`, and `src/ui/smooth_fonts.h` (exact bitmap match to the ST7796 panel):

| Home | Apps (`4×3` grid) |
|---|---|
| ![Home](docs/screenshots/home.png) | ![Apps](docs/screenshots/more.png) |

| PC Live | PC Deck |
|---|---|
| ![PC Live](docs/screenshots/pc_live.png) | ![PC Deck](docs/screenshots/pc_deck.png) |

| Markets | Media |
|---|---|
| ![Markets](docs/screenshots/markets.png) | ![Media](docs/screenshots/music.png) |

| Radar | Weather |
|---|---|
| ![Radar](docs/screenshots/radar.png) | ![Weather](docs/screenshots/weather.png) |

## Quick Start

### Windows (one command)
```powershell
.\esp32-cyd\setup.ps1
```
Checks PlatformIO, builds `pc-hub` (if `cargo` is installed), reads your local IP and token from `%USERPROFILE%\.config\kt3hub\hub.conf` if present, generates gitignored `esp32-cyd\include\secrets.h`, builds the firmware, and flashes the auto-detected COM port.

Useful flags:
- `-NoUpload` — build only without flashing
- `-Port COM3` — specify serial port explicitly
- `-Ssid "YourWiFi" -Password "secret"` — bake default Wi-Fi credentials
- `-SkipHub` — skip building `pc-hub`
- `-RenderPreviews` — regenerate host simulator PNGs

### Linux / macOS
```bash
chmod +x esp32-cyd/setup.sh && ./esp32-cyd/setup.sh
```

### USB-Serial Mode (no Wi-Fi router needed)
1. Start the PC backend (`pc-hub\target\release\kt3hub.exe`).
2. Plug the CYD in via USB and run:
```powershell
python esp32-cyd\tools\usb_bridge.py
```
Auto-detects CH340/CP210x serial port (`460800` baud), reads your `hub.conf` token locally, disables the ESP32 Wi-Fi radio to free heap, and forwards framed HTTP-like requests plus base64 `96×96` RGB565 album art.

### Wi-Fi Mode & Provisioning Portal
If Wi-Fi credentials are empty, or if you hold **BOOT (`GPIO 0`) for 4 s**, or tap **Settings → AP Setup**, the board starts an open SoftAP named **`CYD-Desk-Setup`**. Join it on your phone, open **`http://192.168.4.1`**, and save Wi-Fi + hub settings to NVS.

## Navigation & Touch Design

Designed for fingers on a 3.5" resistive touchscreen (`~6.5 px/mm`) viewed at desk distance:
- **No persistent bottom dock** and no crammed `LIVE`/`DECK` top toggles.
- **Home** opens full-bleed with clock, status dot, weather, media/PC card, market pulse, next event, and one **`Apps` (`96×52`)** button.
- **Horizontal swipe** (`|dx| >= 72 px`, `|dy| < 48 px`) cycles `Home ↔ PC ↔ Media ↔ Markets ↔ Radar`.
- **`Apps`** shows a full-screen `4×3` launcher (`107×76 px` tiles): Home, PC, Media, Markets, Radar, Weather, Comms, Timer, Clipboard, Pinned, Settings, Sync.
- Every primary control is `42–76 px` tall with `8–10 px` gaps. Release events require matching `down_page`, drag filtering, and queue flush (`xQueueReset`) on page transitions to prevent ghost taps across screens.

## Architecture

- **Frontend** (`src/ui/glass_gfx.*`, `src/ui/ui_screens.*`, `src/ui/smooth_fonts.h`, `src/ui/qr.h`, `src/ui/ui_gfx_backend.h`) — OS-independent rendering and layout. Compiles natively on host via `tools/build_sim.ps1`.
- **Firmware backend** (`src/board/`, `src/touch/`, `src/net/`, `src/ui/ui_gfx_esp32.cpp`, `src/ui/ui_task.*`, `src/main.cpp`) — FreeRTOS tasks, `esp_task_wdt`, mutex-arbitrated HSPI bus, USB-Serial framing, HTTP/1.0 + FNV-1a ETag (`304`) fallback, SoftAP portal, NVS storage.
- **PC backend** (`../pc-hub/`) — Rust Windows companion serving `/state`, `/pc`, `/now`, `/art/<id>?fmt=rgb565`, `/radar`, `/news`, `/stock`, `/comms`, `/clip`, `/pin`, `/deck/*`, and `/call/*`.

| Task | Core | Priority | Stack | Purpose |
|---|---:|---:|---:|---|
| `cyd_touch` | 1 | 5 | 3.5 KB | 100 Hz XPT2046 median-3 sampling |
| `cyd_ui` | 1 | 4 | 10 KB | Sole `TFT_eSPI` owner, partial dirty updates, timer, standby |
| `cyd_net` | 0 | 3 | 12 KB | USB-Serial link, Wi-Fi STA/AP fallback, HTTP/1.0 + ETag |

## Hardware Pinout (`ESP32-3248S035R`)

| Signal | GPIO | Notes |
|---|---|---|
| LCD SCLK / MOSI / MISO | `14 / 13 / 12` | Shared HSPI (40 MHz LCD, 2.5 MHz touch) |
| LCD CS / DC / RST / BL | `15 / 2 / -1 / 27` | `ST7796_DRIVER`, `TFT_BGR`, `invertDisplay(false)`, 5 kHz PWM |
| Touch CS / IRQ | `33 / 36` | XPT2046 (`g_spi_bus_mutex` guarded) |
| Speaker amp | `26` | Clamped `LOW` at boot |
| RGB LED | `4 / 16 / 17` | Held `HIGH` (off) |
| BOOT button | `0` | 4 s hold starts `CYD-Desk-Setup` AP |

## Memory Footprint

```
RAM:   31.9% (104,608 / 327,680 bytes)
Flash: 31.5% (991,941 / 3,145,728 bytes)
```

## Host Preview Renderer

Build and inspect all 24 screens without hardware (requires `g++` and Python `Pillow`):
```powershell
.\esp32-cyd\tools\build_sim.ps1
```
Previews are written to `esp32-cyd/previews/` (gitignored).

## Requirements & Notes

- **PC companion (`pc-hub`)** targets Windows (`win_bridge.rs` uses Windows media/power/system APIs). The ESP32 firmware itself builds cleanly on Windows, Linux, and macOS via PlatformIO.
- **No secrets tracked**: `esp32-cyd/include/secrets.h` and `%USERPROFILE%\.config\kt3hub\hub.conf` are excluded from git. Copy `esp32-cyd/include/secrets.example.h` if configuring manually.
- **License**: No license file has been added yet, so reuse rights are not explicitly granted until you choose one.
