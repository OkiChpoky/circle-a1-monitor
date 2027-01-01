#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
SKETCH_DIR="$ROOT/circle_a1_monitor"
OUT_DIR="${OUT_DIR:-$ROOT/build}"
FQBN="${FQBN:-esp32:esp32:esp32c3:CDCOnBoot=cdc,CPUFreq=160,FlashFreq=80,FlashMode=qio,FlashSize=4M,PartitionScheme=huge_app}"

# arduino-cli needs the Arduino fork of ctags (5.8-arduino*) to generate
# compatible function prototypes. System Universal/Exuberant ctags produces
# prototypes without return types.
if [ -z "${CTAGS_DIR:-}" ]; then
  if [ -x "$HOME/.local/bin/ctags-arduino/ctags" ] && "$HOME/.local/bin/ctags-arduino/ctags" --version 2>/dev/null | grep -q 'arduino'; then
    CTAGS_DIR="$HOME/.local/bin/ctags-arduino"
  elif command -v ctags >/dev/null 2>&1 && ctags --version 2>/dev/null | grep -q 'arduino'; then
    CTAGS_DIR="$(dirname "$(command -v ctags)")"
  else
    echo "error: Arduino ctags (5.8-arduino*) not found." >&2
    echo "Install arduino/ctags v5.8-arduino12 and set CTAGS_DIR to the directory containing its ctags binary." >&2
    exit 1
  fi
fi

mkdir -p "$OUT_DIR"
arduino-cli compile \
  --fqbn "$FQBN" \
  --build-property "runtime.tools.ctags.path=$CTAGS_DIR" \
  --output-dir "$OUT_DIR" \
  "$SKETCH_DIR"

MERGED="$OUT_DIR/circle_a1_monitor.ino.merged.bin"
if [ -f "$MERGED" ]; then
  VERSION="$(sed -n 's/^#define FW_VERSION "\(.*\)"/\1/p' "$SKETCH_DIR/circle_a1_monitor.ino" | head -n1)"
  RELEASE="$OUT_DIR/circle-a1-monitor-${VERSION}-merged.bin"
  cp "$MERGED" "$RELEASE"
  echo
  echo "Merged image: $RELEASE"
fi
