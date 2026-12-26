# Installation Guide

## Requirements

- **Hardware**: Sunton CYD `ESP32-3248S035R` (3.5-inch ST7796, XPT2046 resistive touch) and a USB data cable (charge-only cables will not enumerate a COM port).
- **Windows Host**: Windows 10/11 (PowerShell 5.1+ for SMTC media/telemetry bridge).
- **Build Tools**:
  - [PlatformIO CLI](https://platformio.org/install/cli) (`pio`)
  - [Rust toolchain](https://rustup.rs/) (`cargo`)
  - Python 3.9+ with packages in `firmware/tools/requirements.txt` (`pyserial`, `Pillow`)
  - Optional (host simulator & unit tests): MinGW `g++` (C++17)

## 1. Flash the Firmware

```powershell
cd firmware
Copy-Item include\secrets.example.h include\secrets.h
# Optional: edit include\secrets.h only if you want Wi-Fi fallback baked in.
pio run -t upload --upload-port COM3
```

Replace `COM3` with your board's port (`Get-CimInstance Win32_SerialPort` or Device Manager -> Ports).

## 2. Build the PC Companion Hub

```powershell
cd pc-hub
cargo build --release
```

The binary is emitted at `pc-hub\target\release\kt3hub.exe`. On first launch it generates a configuration file and token at `%USERPROFILE%\.config\kt3hub\hub.conf` and serves:

- Device API: `http://0.0.0.0:8765` (token-protected via `X-Kt3-Token`)
- Companion UI: `http://127.0.0.1:8766` (loopback-only config dashboard)

## 3. Run the USB Bridge

```powershell
python -m pip install -r firmware\tools\requirements.txt
powershell -ExecutionPolicy Bypass -File firmware\tools\start_cyd_desk.ps1
```

Or run directly:

```powershell
python -u firmware\tools\usb_bridge.py
```

`usb_bridge.py` checks `http://127.0.0.1:8765/health`, starts `kt3hub.exe` if absent, locates the CH340/CP210x/FTDI serial port automatically, and reconnects if the cable is replugged.

### Run Automatically at Windows Login

```powershell
powershell -ExecutionPolicy Bypass -File firmware\tools\install_autostart.ps1
```

To remove the Startup shortcut:

```powershell
powershell -ExecutionPolicy Bypass -File firmware\tools\install_autostart.ps1 -Remove
```

Once installed, Antigravity or any terminal does not need to remain open.

## 4. Optional Wi-Fi Fallback

1. Hold the onboard **BOOT** button (`GPIO 0`) for 4 seconds (or open Settings -> Setup Portal).
2. Connect to Wi-Fi network `CYD-Desk-Setup` and open `http://192.168.4.1`.
3. Enter your Wi-Fi SSID/password, PC LAN IP, port (`8765`), and hub token from `hub.conf`.
4. Save; the board reboots into STA mode whenever the USB bridge is not attached.

## 5. Run Host Tests and UI Simulator

From `firmware/`:

```powershell
# Parser & touch-calibration unit tests (NaN/Inf, bounds, CRC, collinearity)
g++ -std=gnu++17 -O2 -Wall -Wextra -Iinclude -Isrc tools/test_parser_cal.cpp src/net/http_parser.cpp src/touch/calibration.cpp -o previews/test_parser_cal.exe -lm
.\previews\test_parser_cal.exe

# Human-interaction navigation and out-of-bounds stress harness
g++ -std=gnu++17 -O2 -Wall -Wextra -Iinclude -Isrc tools/ui_stress_test.cpp src/ui/glass_gfx.cpp src/ui/ui_screens.cpp src/net/http_parser.cpp -o previews/ui_stress_test.exe -lm
.\previews\ui_stress_test.exe

# Render all 24 screens to PNG (uses firmware/previews/)
powershell -ExecutionPolicy Bypass -File tools\build_sim.ps1
```

## Troubleshooting

- **Port busy during flash**: Stop `usb_bridge.py` before running `pio run -t upload`.
- **No media or artwork on Brave/YouTube**: Verify `%USERPROFILE%\.config\kt3hub\cache\bridge-stderr.log` is empty and confirm Windows shows media controls in the volume flyout.
- **Wrong touch orientation**: Run Settings -> Recalibrate on the board (5-point touch matrix saved in NVS).
- **HTTP 403 over USB**: `usb_bridge.py` reloads `hub.conf` once automatically; restart the bridge if you edited `hub.conf` while it was idle.
