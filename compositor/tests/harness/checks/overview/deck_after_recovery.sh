#!/usr/bin/env bash
# Deck: the cards are drawn again after the renderer was replaced, whether the overview was open at the time or not.
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"

cat >> "$ANDROMEDA_CONFIG" <<'CONFIG'
[output."HEADLESS-1"]
workspaces = 3
[appearance.shadow]
enabled = false
[overview]
style = "deck"
background_blur = false
[animation]
enabled = false
CONFIG
"$ANDROMEDA" msg config-reload > /dev/null
readonly SHOT="$ANDROMEDA_RUNTIME_DIR/shot.png"
mkfifo "$ANDROMEDA_RUNTIME_DIR/control"
FILL_COLOR=0xFF00FF00 REPAINT_ON_STDIN=1 FOLLOW_CONFIGURES=1 "$ANDROMEDA_UNMAP_CLIENT" window 400 300 \
  <> "$ANDROMEDA_RUNTIME_DIR/control" > "$ANDROMEDA_RUNTIME_DIR/window.log" 2>&1 &
await_events "$ANDROMEDA_RUNTIME_DIR/window.log" mapped 1
"$ANDROMEDA" settle
green() { grim "$SHOT"; "$ANDROMEDA_PIXEL_PROBE" "$SHOT" count 'g > 0.8 && r < 0.2 && b < 0.2'; }
recover() {
  local mark=$(($(wc -l < "$ANDROMEDA_LOG") + 1))
  "$ANDROMEDA" renderer-recover > /dev/null
  await_log_since "$mark" "renderer recreated"
  printf G > "$ANDROMEDA_RUNTIME_DIR/control"
  sleep 0.3 # real time: the client commits on its next frame callback
  "$ANDROMEDA" settle
}

"$ANDROMEDA" msg overview-open > /dev/null
"$ANDROMEDA" settle
before=$(green)
((before > 30000)) || { echo "setup: the card shows $before green pixels"; exit 1; }
recover
open=$(green)
"$ANDROMEDA" msg overview-close > /dev/null
"$ANDROMEDA" settle
recover
"$ANDROMEDA" msg overview-open > /dev/null
"$ANDROMEDA" settle
closed=$(green)
if ((open < before * 95 / 100 || closed < before * 95 / 100)); then
  echo "green card pixels: $before before, $open after a recovery while open, $closed after one while closed"
  exit 1
fi
