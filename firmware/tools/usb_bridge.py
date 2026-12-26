#!/usr/bin/env python3
"""CYD Desk USB-Serial Bridge — plug-and-play proxy to local pc-hub.

Automatically launches pc-hub (kt3hub.exe) if it is not already running,
auto-detects the ESP32 CH340/CP210x COM port, and reconnects on replug.

Usage:
    python tools/usb_bridge.py              # auto-start hub + auto-detect COM port
    python tools/usb_bridge.py --port COM3  # explicit COM port
"""
import argparse
import base64
import http.client
import os
import re
import subprocess
import sys
import time
import urllib.error
import urllib.request

import serial
import serial.tools.list_ports


def load_hub_conf():
    conf_path = os.path.join(os.path.expanduser("~"), ".config", "kt3hub", "hub.conf")
    port = 8765
    token = ""
    if os.path.exists(conf_path):
        with open(conf_path, "r", encoding="utf-8", errors="ignore") as f:
            for line in f:
                m = re.match(r"^\s*port\s*=\s*(\d+)", line)
                if m:
                    port = int(m.group(1))
                m = re.match(r"^\s*token\s*=\s*(.+?)\s*$", line)
                if m:
                    token = m.group(1)
    return port, token


def hub_healthy(base_url):
    try:
        with urllib.request.urlopen(base_url + "/health", timeout=0.8) as resp:
            return resp.status == 200
    except Exception:
        return False


def ensure_hub_running(hub_port):
    base_url = f"http://127.0.0.1:{hub_port}"
    if hub_healthy(base_url):
        return None
    here = os.path.dirname(os.path.abspath(__file__))
    candidates = [
        os.path.abspath(os.path.join(here, "..", "..", "pc-hub", "target", "release", "kt3hub.exe")),
        os.path.abspath(os.path.join(here, "..", "kt3hub.exe")),
        os.path.abspath(os.path.join(here, "kt3hub.exe")),
    ]
    exe = next((c for c in candidates if os.path.exists(c)), None)
    if not exe:
        print("[usb_bridge] WARN: kt3hub.exe not found; start pc-hub manually.")
        return None
    flags = 0x08000000 if os.name == "nt" else 0  # CREATE_NO_WINDOW on Windows
    print(f"[usb_bridge] Auto-starting backend: {exe}")
    proc = subprocess.Popen(
        [exe],
        stdout=subprocess.DEVNULL,
        stderr=subprocess.DEVNULL,
        creationflags=flags,
    )
    for _ in range(25):
        if hub_healthy(base_url):
            break
        time.sleep(0.2)
    return proc


def auto_detect_port():
    ports = list(serial.tools.list_ports.comports())
    for p in ports:
        desc = (p.description or "").upper()
        if any(k in desc for k in ("CH340", "CP210", "USB-SERIAL", "UART", "ESP", "FTDI")):
            return p.device
    return None


class HubClient:
    def __init__(self, host, port):
        self.host = host
        self.port = port
        self._conn = None

    def close(self):
        if self._conn is not None:
            try:
                self._conn.close()
            except Exception:
                pass
            self._conn = None

    def request(self, token, method, path, inm):
        headers = {"Connection": "keep-alive"}
        if token:
            headers["X-Kt3-Token"] = token
        if inm and inm != "-":
            headers["If-None-Match"] = inm
        for attempt in range(2):
            try:
                if self._conn is None:
                    self._conn = http.client.HTTPConnection(self.host, self.port, timeout=1.8)
                self._conn.request(method, path, headers=headers)
                resp = self._conn.getresponse()
                body = resp.read()
                etag = resp.getheader("ETag", "-") or "-"
                ctype = resp.getheader("Content-Type", "") or ""
                if resp.status == 304:
                    return 304, inm or "-", "", b""
                return resp.status, etag, ctype, body
            except (http.client.HTTPException, OSError):
                self.close()
                if attempt == 1:
                    return 503, "-", "", b""
        return 503, "-", "", b""


def send_line(ser, line):
    ser.write((line + "\n").encode("utf-8", errors="replace"))


def handle_req(ser, client, token_box, line):
    parts = line.split(" ", 4)
    if len(parts) < 4:
        rid = parts[1] if len(parts) >= 2 else "0"
        send_line(ser, f"@RES {rid} 400 0 -")
        send_line(ser, f"@END {rid}")
        ser.flush()
        return
    req_id, method, path = parts[1], parts[2], parts[3]
    inm = parts[4].strip() if len(parts) >= 5 else "-"
    is_bin_req = ("fmt=rgb565" in path) or (path == "/pin/art")

    status, etag, ctype, body = client.request(token_box[0], method, path, inm)
    if status in (401, 403):
        _, fresh = load_hub_conf()
        if fresh and fresh != token_box[0]:
            token_box[0] = fresh
            status, etag, ctype, body = client.request(token_box[0], method, path, inm)

    if is_bin_req or ("octet-stream" in ctype):
        send_line(ser, f"@BIN {req_id} {status} {len(body)}")
        if status == 200 and body:
            # 192 raw bytes -> 256 base64 chars; single flush at @END avoids Windows 15.6ms timer stall
            t_next = time.monotonic()
            for i in range(0, len(body), 192):
                b64 = base64.b64encode(body[i:i + 192]).decode("ascii")
                send_line(ser, f"@B {b64}")
                t_next += 0.0055
                rem = t_next - time.monotonic()
                if rem > 0.002:
                    time.sleep(0.001)
        send_line(ser, f"@END {req_id}")
    else:
        etag_clean = etag.replace(" ", "") if etag else "-"
        send_line(ser, f"@RES {req_id} {status} {len(body)} {etag_clean}")
        if status == 200 and body:
            # Normalize CRLF/LF only (avoid str.splitlines() splitting Unicode line breaks)
            txt = body.decode("utf-8", errors="replace").replace("\r\n", "\n").replace("\r", "\n")
            for txt_line in txt.split("\n"):
                send_line(ser, txt_line)
        send_line(ser, f"@END {req_id}")
    ser.flush()


def run_bridge(port, baud, hub_port, token):
    base_url = f"http://127.0.0.1:{hub_port}"
    ensure_hub_running(hub_port)
    # Re-read hub.conf in case kt3hub generated a fresh token on first launch
    if not token:
        _, token = load_hub_conf()
    token_box = [token]
    client = HubClient("127.0.0.1", hub_port)
    print(f"[usb_bridge] Forwarding USB <-> {base_url} (token={'set' if token else 'none'})")
    while True:
        dev = port or auto_detect_port()
        if not dev:
            print("[usb_bridge] Waiting for CYD serial port...")
            time.sleep(1.5)
            continue
        try:
            ser = serial.Serial(port=None, baudrate=baud, timeout=0.25, write_timeout=2.0)
            ser.port = dev
            ser.dtr = False
            ser.rts = False
            ser.open()
            with ser:
                print(f"[usb_bridge] Connected to {dev} @ {baud} baud")
                send_line(ser, "@PONG")
                ser.flush()
                req_count = 0
                last_pong = time.monotonic()
                while True:
                    raw = ser.readline()
                    now = time.monotonic()
                    if not raw:
                        if now - last_pong >= 3.0:
                            send_line(ser, "@PONG")
                            ser.flush()
                            last_pong = now
                        continue
                    line = raw.decode("utf-8", errors="ignore").strip()
                    if not line:
                        continue
                    if line.startswith("@HELLO"):
                        send_line(ser, "@HELLO_ACK")
                        ser.flush()
                        last_pong = now
                        print(f"[usb_bridge] Handshake OK: {line}")
                    elif line.startswith("@REQ "):
                        handle_req(ser, client, token_box, line)
                        last_pong = now
                        req_count += 1
                        if req_count == 1 or req_count % 25 == 0:
                            print(f"[usb_bridge] Served {req_count} USB requests")
        except (serial.SerialException, OSError) as e:
            client.close()
            print(f"[usb_bridge] Serial disconnected ({e}); retrying in 1.5s...")
            time.sleep(1.5)
        except KeyboardInterrupt:
            client.close()
            print("\n[usb_bridge] Stopped.")
            return


def main():
    p = argparse.ArgumentParser()
    p.add_argument("--port", default="", help="COM port (default: auto-detect)")
    p.add_argument("--baud", type=int, default=460800)
    p.add_argument("--hub-port", type=int, default=0)
    p.add_argument("--token", default="")
    args = p.parse_args()
    hp, tok = load_hub_conf()
    run_bridge(args.port, args.baud, args.hub_port or hp, args.token or tok)


if __name__ == "__main__":
    main()
