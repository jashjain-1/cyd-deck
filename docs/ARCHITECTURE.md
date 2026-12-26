# Architecture

## System Overview

CYD Deck splits presentation and host telemetry across two processes and two ESP32 cores so UI input stays responsive even when HTTP/SMTC calls stall.

```mermaid
flowchart LR
  subgraph PC["Windows Host"]
    SMTC["WinRT SMTC + BitmapDecoder"]
    PS["PowerShell Bridge (win_bridge.rs)"]
    HUB["kt3hub.exe (Rust, :8765 / :8766)"]
    BRG["usb_bridge.py (keep-alive proxy)"]
    SMTC --> PS --> HUB --> BRG
  end

  subgraph ESP["ESP32-3248S035R (240 MHz, 320 KB RAM)"]
    NET["Core 0: cyd_net (prio 3, 12 KB stack)"]
    UI["Core 1: cyd_ui (prio 4, 10 KB stack)"]
    TCH["Core 1: cyd_touch (prio 5, 3.5 KB stack)"]
    SUP["Core 1: loop() supervisor (prio 1)"]
    LCD["ST7796 480x320 (40 MHz HSPI)"]
    XPT["XPT2046 Touch (2.5 MHz HSPI)"]
    LED["RGB LED GPIO 4/16/17 (LEDC)"]
    NET <-->|"g_state_mutex / g_art_mutex"| UI
    TCH -->|"g_touch_queue"| UI
    UI -->|"g_cmd_queue"| NET
    UI -->|"g_spi_bus_mutex"| LCD
    TCH -->|"g_spi_bus_mutex"| XPT
    UI --> LED
  end

  BRG <-->|"USB-Serial 460800 baud"| NET
```

## FreeRTOS Task Topology

| Task | Core | Priority | Stack | Role |
|---|---|---|---|---|
| `cyd_touch` | 1 | 5 | `3584 B` | 100 Hz XPT2046 sampling, median-3 filter, EMA smoothing, debounced DOWN/MOVE/UP events |
| `cyd_ui` | 1 | 4 | `10240 B` | Sole `TFT_eSPI` owner, gesture/slider/long-press engine, partial dirty rendering, RGB LED controller |
| `cyd_net` | 0 | 3 | `12288 B` | USB-Serial client (primary), Wi-Fi STA + SoftAP portal (fallback), ETag polling, command coalescing |
| `loop()` | 1 | 1 | Arduino default | Software heartbeat supervisor and sustained low-heap check |

### Concurrency Rules

- **Mutex order and non-blocking I/O**: `usb_link.cpp` and `net_task.cpp` read all serial/TCP payloads into off-mutex buffers before briefly locking `g_state_mutex` (`<= 100 ms`).
- **HSPI arbitration**: `touch_hal.cpp` returns `XPT_BUSY` when `g_spi_bus_mutex` is held by a screen redraw so busy periods never fabricate a finger lift. `gfx_push_rect()` checks `s_bus_held` before touching SPI.
- **Optimistic unison holds**: Control changes (volume, brightness, seek, mic/speaker mute, play/pause) arm a `1.8 s` deadline and write directly to `g_app_state` so stale polls cannot snap UI sliders back.
- **Watchdog layering**: Hardware `esp_task_wdt` (`20 s`) runs on `cyd_touch`, `cyd_ui`, and `cyd_net` so a deadlocked task produces a panic backtrace. The software supervisor (`24 s`, wrap-safe signed diff with `__atomic_load_n`) acts as a secondary recovery net alongside sustained low-heap detection (`< 14 KB` for `10 s`).

## USB-Serial Wire Protocol (`460800` baud)

Framed ASCII lines avoid raw binary collision with boot logs and keep RX buffering simple (`USB_RX_BUF_SIZE = 8192`).

```mermaid
sequenceDiagram
  participant ESP as ESP32 cyd_net
  participant BRG as usb_bridge.py
  participant HUB as kt3hub.exe

  ESP->>BRG: "@HELLO CYD-Desk 1.0.0"
  BRG-->>ESP: "@HELLO_ACK"
  ESP->>BRG: "@REQ 42 GET /state etag123"
  BRG->>HUB: "GET /state (If-None-Match: etag123)"
  HUB-->>BRG: "200 OK (TSV body, ETag: etag124)"
  BRG-->>ESP: "@RES 42 200 <len> etag124"
  BRG-->>ESP: "<TSV lines>"
  BRG-->>ESP: "@END 42"
```

- **Binary payloads** (`/art/<id>?fmt=rgb565` and `/pin/art`) use `@BIN <id> <status> <len>`, `192`-byte chunks encoded as `@B <256 base64 chars>`, and `@END <id>`. Invalid base64 lines return `0` bytes instead of shifting quartet alignment.
- **Strict commits**: ETags and state snapshots are committed only after receiving `@END <id>` matching the active request ID. Oversized lines drain to `\n` and discard cleanly.
- **Timeout alignment**: `usb_bridge.py` keeps a persistent `http.client.HTTPConnection` with a `1.8 s` timeout, strictly below the ESP32 `2.6 s` header wait.
- **Zero-reset connect**: `usb_bridge.py` sets `dtr = False` and `rts = False` before `ser.open()`.

## Security Boundaries

- **USB host bridge**: Reads auth token from `~/.config/kt3hub/hub.conf` and reloads once on HTTP `401`/`403`. Malformed `@REQ` lines return `@RES <id> 400 0 -` and `@END <id>`.
- **`pc-hub` API (`:8765`)**: Validates `X-Kt3-Token` on device routes and strips/allowlists `CALL|`, `NOTIF|dismiss|`, `DECK|launch|`, and `DECK|shortcut|` parameters before forwarding to the PowerShell stdin pipe.
- **`pc-hub` companion UI (`:8766`)**: Enforces loopback `Host`/`Origin` checks on `/api/*`, rejects blanking `token`, and filters `ics` URLs to `http://`/`https://`.
- **Open SoftAP portal (`CYD-Desk-Setup`)**: Never echoes saved `wifi_pass` or `hub_token` into HTML; blank submissions preserve existing NVS secrets.

## Onboard RGB LED Priority

1. Standby / PC locked: OFF
2. Incoming call: alternating emerald / coral pulse
3. Focus timer finished: emerald pulse
4. New notification: `4.5 s` sky-blue pulse
5. Job banner active: steady emerald glow
6. Media playing: soft ambient breathing matched to album-art average color (max ~22% duty)
7. Media paused: dim warm amber ember
8. Hub disconnected: slow dim amber breath
9. Idle healthy: OFF

## Known Constraints

- **No OTA slots**: Default `partitions.csv` uses a single `3 MB` factory app partition (`0x300000`); firmware updates require USB.
- **Single-host USB**: Windows/macOS/Linux do not permit a USB-Serial microcontroller to auto-execute arbitrary host binaries on an untouched PC; run `start_cyd_desk.ps1` (or `install_autostart.ps1`) once per PC.
- **CPU temperature**: Many mobile CPUs do not expose die temperature to unprivileged WMI; UI displays `--` unless a sensor source (for example LibreHardwareMonitor) is active.
- **Touch calibration matrix**: Default fallback seeds calibration matching the `ESP32-3248S035R` panel signature (`raw X` inverted, `raw Y` positive); use Settings -> Recalibrate for alternate panels.
