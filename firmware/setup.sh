#!/usr/bin/env bash
# Single-command setup for Linux/macOS (builds firmware & optional pc-hub)
set -euo pipefail
CYD_ROOT="$(cd "$(dirname "$0")" && pwd)"
REPO_ROOT="$(dirname "$CYD_ROOT")"

if ! command -v pio >/dev/null 2>&1; then
  python3 -m pip install --upgrade platformio
fi

if [[ -f "$REPO_ROOT/pc-hub/Cargo.toml" ]] && command -v cargo >/dev/null 2>&1; then
  echo "[1/3] Building pc-hub..."
  (cd "$REPO_ROOT/pc-hub" && cargo build --release)
fi

if [[ ! -f "$CYD_ROOT/include/secrets.h" ]]; then
  echo "[2/3] Creating include/secrets.h from template..."
  cp "$CYD_ROOT/include/secrets.example.h" "$CYD_ROOT/include/secrets.h"
fi

echo "[3/3] Compiling ESP32-3248S035R firmware..."
(cd "$CYD_ROOT" && pio run)
echo "Done. Flash with: pio run -t upload --upload-port /dev/ttyUSB0"
