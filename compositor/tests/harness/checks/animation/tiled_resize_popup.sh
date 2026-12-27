#!/usr/bin/env bash
# A menu that is open while its window's tile resizes stays visible through the whole slide.
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"

readonly IMAGE="$ANDROMEDA_RUNTIME_DIR/resize-popup.png"
readonly LOG="$ANDROMEDA_RUNTIME_DIR/resize-popup.log"
readonly FIFO="$ANDROMEDA_RUNTIME_DIR/resize-popup"

cat >> "$ANDROMEDA_CONFIG" <<'CONFIG'

[layout]
mode = "master"
CONFIG
"$ANDROMEDA" msg config-reload > /dev/null
"$ANDROMEDA" clock-freeze > /dev/null

mkfifo "$FIFO"
exec 7<> "$FIFO"
"${ANDROMEDA_POPUP_CLIENT:-./build-debug/tests/popup-client}" --popup-on-stdin < "$FIFO" > "$LOG" 2>&1 &
await_count 1
"$ANDROMEDA" clock-advance 3000 > /dev/null
echo >&7
await_lines "$LOG" popup-mapped 1 0.025
"$ANDROMEDA" clock-advance 1000 > /dev/null

menu_pixels() {
  grim "$IMAGE"
  "$ANDROMEDA_PIXEL_PROBE" "$IMAGE" count 'r > 0.85 && g > 0.6 && g < 0.72 && b < 0.3'
}

before=$(menu_pixels)
if ((before < 5000)); then
  echo "the menu did not open: $before pixels"
  exit 1
fi
FOLLOW_CONFIGURES=1 FILL_COLOR=0xFF0000FF "$ANDROMEDA_UNMAP_CLIENT" resize-popup-side 640 720 \
  > "$ANDROMEDA_RUNTIME_DIR/side.log" 2>&1 &
await_window resize-popup-side
for frame in $(seq 6); do
  "$ANDROMEDA" clock-advance 32 > /dev/null
  shown=$(menu_pixels)
  if ((shown < before * 9 / 10)); then
    echo "the menu vanished as its window shrank: frame $frame shows $shown of $before pixels"
    exit 1
  fi
done
echo "the menu stayed visible while its window's tile resized"
