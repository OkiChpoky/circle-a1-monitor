#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
PORT="${PORT:-/dev/ttyACM0}"
BAUD="${BAUD:-460800}"
FULL=0

for arg in "$@"; do
  case "$arg" in
    --full) FULL=1 ;;
    -h|--help)
      echo "Usage: tools/flash.sh [--full] [port]"
      echo "  default : write the application at 0x10000 (keeps NVS settings)"
      echo "  --full  : write the merged image at 0x0 (erases all flash/settings)"
      exit 0
      ;;
    *) PORT="$arg" ;;
  esac
done

ESPTOOL=""
for base in "$(getent passwd "${SUDO_USER:-$USER}" 2>/dev/null | cut -d: -f6 || true)" "$HOME"; do
  [ -z "$base" ] && continue
  for candidate in "$base"/.arduino15/packages/esp32/tools/esptool_py/*/esptool; do
    [ -x "$candidate" ] && ESPTOOL="$candidate"
  done
done
if [ -z "$ESPTOOL" ]; then
  ESPTOOL="$(command -v esptool || command -v esptool.py || true)"
fi
if [ -z "$ESPTOOL" ]; then
  echo "error: esptool not found (install the arduino-esp32 core or esptool)" >&2
  exit 1
fi

APP_BIN="$ROOT/build/circle_a1_monitor.ino.bin"
MERGED_BIN="$ROOT/build/circle_a1_monitor.ino.merged.bin"

if [ "$FULL" = "1" ]; then
  [ -f "$MERGED_BIN" ] || { echo "error: $MERGED_BIN not found; run tools/build.sh" >&2; exit 1; }
  echo "Full flash: bootloader + partitions + app at 0x0."
  echo "WARNING: this erases the NVS partition (WiFi, Web UI password, printer and OTA settings)."
  exec "$ESPTOOL" --chip esp32c3 -p "$PORT" -b "$BAUD" write_flash 0x0 "$MERGED_BIN"
fi

[ -f "$APP_BIN" ] || { echo "error: $APP_BIN not found; run tools/build.sh" >&2; exit 1; }
echo "Application update: writing circle_a1_monitor.ino.bin at 0x10000."
echo "Bootloader, partitions and NVS settings are kept."
exec "$ESPTOOL" --chip esp32c3 -p "$PORT" -b "$BAUD" write_flash 0x10000 "$APP_BIN"
