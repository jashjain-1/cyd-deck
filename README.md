# CYD Deck

A dual-core FreeRTOS desk display and PC control deck for the **Sunton CYD `ESP32-3248S035R`** (3.5-inch 480x320 ST7796, XPT2046 resistive touch, 4 MB flash, no PSRAM) paired with a lightweight Rust Windows companion hub (`pc-hub`).

Primary transport runs over **USB-Serial at 460800 baud** via a framed ASCII/base64 bridge (`@REQ`/`@RES`/`@BIN`/`@END`) so no Wi-Fi credentials are required on the device. Wi-Fi STA with an automatic `CYD-Desk-Setup` SoftAP portal remains available as a fallback.

![Home screen](docs/screenshots/home.png)

## Features

- **Direct `TFT_eSPI` rendering engine** (no LVGL) with embedded 4-bit anti-aliased Plus Jakarta Sans fonts in PROGMEM (`0 B` RAM) and partial dirty updates for low flicker.
- **USB-Serial auto-connect** with persistent local HTTP keep-alive, token auto-reload, automatic `kt3hub.exe` launch, and reconnect on unplug/replug.
- **Live PC telemetry and controls**: GPU/CPU load, temps, VRAM, clocks, power, RAM, disk, battery, FPS/latency, mic/speaker mute toggles, lock/sleep, focus mode, audio output switch, power plan cycle, and display brightness slider.
- **Media and album artwork**: Windows SMTC session tracking (including YouTube on Brave/Chrome/Edge, Spotify, VLC) with WinRT `BitmapDecoder` WebP/AVIF/JPEG/PNG support, 96x96 RGB565 cover art, drag-to-seek, drag-to-volume, long-press repeat (`450 ms` hold, `150 ms` step), and optimistic hold windows so PC and board stay in unison.
- **Markets, news, radar, weather, and comms**: NSE/BSE gainers/losers with sparklines, stock detail charts (`1D`/`1W`/`1M`/`1Y`), categorized news reader, local ADS-B flight radar, weather forecast, meetings/tasks/notifications, focus timer, clipboard QR share, and pinned notes/images.
- **Input and hardware integration**: 5-point NVS-backed affine touch calibration with `isfinite()` and CRC32 validation, swipe navigation (left/right between core pages, up Home->Apps, down Apps->close, left-edge right swipe Back), and dynamic onboard active-LOW RGB LED (`GPIO 4/16/17`) synchronized to calls, timer completion, notifications, album art color, and offline state.
- **Reliability**: Dual watchdog (`esp_task_wdt` 20 s + wrap-safe 24 s software heartbeat supervisor), bounded SPI mutex arbitration distinguishing busy bus from finger lift, strict `@END` frame commits, and host unit/stress tests.

## Screens

| View | Preview | View | Preview |
|---|---|---|---|
| Home (Media) | ![Home](docs/screenshots/home.png) | Home (PC Summary) | ![Home PC](docs/screenshots/home_pc.png) |
| PC Live | ![PC Live](docs/screenshots/pc_live.png) | PC Deck | ![PC Deck](docs/screenshots/pc_deck.png) |
| Music Player | ![Music](docs/screenshots/music.png) | Markets | ![Markets](docs/screenshots/markets.png) |
| Stock Detail | ![Stock Detail](docs/screenshots/stock_detail.png) | Market News | ![News](docs/screenshots/markets_news.png) |
| Flight Radar | ![Radar](docs/screenshots/radar.png) | Weather | ![Weather](docs/screenshots/weather.png) |
| Comms | ![Comms](docs/screenshots/comms_meets.png) | Focus Timer | ![Timer](docs/screenshots/timer.png) |
| Clipboard QR | ![Clipboard QR](docs/screenshots/clip_qr.png) | Pin Board | ![Pin](docs/screenshots/pin.png) |
| Apps Grid | ![Apps](docs/screenshots/more.png) | Settings | ![Settings](docs/screenshots/settings.png) |
| Standby | ![Standby](docs/screenshots/standby.png) | Call Overlay | ![Call](docs/screenshots/call_popup.png) |
| Job Toast | ![Job Toast](docs/screenshots/job_toast.png) | | |

All screenshots are rendered directly from the embedded `smooth_fonts.h` glyph tables and `ui_screens.cpp` drawing code at native 480x320 resolution.

## Quick Start

1. **Flash the ESP32-3248S035R** (requires PlatformIO CLI):
   ```powershell
   cd firmware
   Copy-Item include\secrets.example.h include\secrets.h
   pio run -t upload --upload-port COM3
   ```
2. **Build the PC companion hub** (requires Rust toolchain, Windows):
   ```powershell
   cd pc-hub
   cargo build --release
   ```
3. **Install bridge dependencies and launch**:
   ```powershell
   python -m pip install -r firmware\tools\requirements.txt
   powershell -ExecutionPolicy Bypass -File firmware\tools\start_cyd_desk.ps1
   ```
   `usb_bridge.py` starts `kt3hub.exe` automatically when `/health` is unreachable, detects the CH340/CP210x/FTDI serial port, and reconnects on replug.

See [docs/INSTALL.md](docs/INSTALL.md) for Wi-Fi fallback, autostart setup, and troubleshooting. See [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) for task layout, wire protocol, memory budgets, and pinout.

## Verified Footprint (ESP32-3248S035R)

Measured from PlatformIO release build (`espressif32 @ 7.1.3`, `cyd_3248s035r`):

- **RAM**: `111,120 / 327,680 B` (`33.9%`)
- **Flash**: `1,002,145 / 3,145,728 B` (`31.9%`)
- **Host tests**: `test_parser_cal.cpp` (`0` failures), `ui_stress_test.cpp` (`55` renders, `0` out-of-bounds, `0` failures)

## Hardware Pinout (`ESP32-3248S035R`)

| Signal | GPIO | Notes |
|---|---|---|
| LCD / Touch MISO | `12` | Shared HSPI (strapping pin; verify alternate board revisions) |
| LCD / Touch MOSI | `13` | Shared HSPI |
| LCD / Touch SCLK | `14` | Shared HSPI |
| LCD CS / DC | `15` / `2` | ST7796, `40 MHz`, `TFT_BGR`, `invertDisplay(false)` |
| Backlight PWM | `27` | 5 kHz 8-bit LEDC ch `0` (`GPIO 21` held HIGH for 2.8" compat) |
| Touch CS / IRQ | `33` / `36` | XPT2046, `2.5 MHz`, Mode `0` |
| RGB LED (R/G/B) | `4` / `16` / `17` | Common-anode active-LOW, LEDC ch `1`/`2`/`3` |
| Speaker Amp | `26` | Clamped LOW at boot |
| BOOT Button | `0` | Active LOW; 4 s hold opens AP setup portal |

## Repository Layout

```text
cyd-deck/
  firmware/        ESP32-3248S035R FreeRTOS firmware, simulator, and host tests
  pc-hub/          Rust Windows companion hub and WinRT media/artwork bridge
  docs/            Architecture, install guide, and native-res screenshots
```

## License

MIT — see [LICENSE](LICENSE). Third-party library licenses (for example `TFT_eSPI`, BSD) remain with their respective owners.
