#!/usr/bin/env bash
# Deck: a client on a card that redraws on every frame callback is paced by the display that shows the card, and an idle
# client that asks for its next frame gets one.
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"
readonly BACKGROUND_CLIENT="${ANDROMEDA_BACKGROUND_CLIENT:-./build-debug/tests/background-client}"
readonly LOG="$ANDROMEDA_RUNTIME_DIR/busy.log" IDLE_LOG="$ANDROMEDA_RUNTIME_DIR/idle.log"

cat >> "$ANDROMEDA_CONFIG" <<'CONFIG'
[output."HEADLESS-1"]
workspaces = 3
[overview]
style = "deck"
background_blur = false
[animation]
enabled = false
CONFIG
"$ANDROMEDA" msg config-reload > /dev/null
mkfifo "$ANDROMEDA_RUNTIME_DIR/idle.control"
REPAINT_ON_STDIN=1 FOLLOW_CONFIGURES=1 "$ANDROMEDA_UNMAP_CLIENT" idle 400 300 \
  <> "$ANDROMEDA_RUNTIME_DIR/idle.control" > "$IDLE_LOG" 2>&1 &
await_events "$IDLE_LOG" mapped 1
"$ANDROMEDA" settle
"$ANDROMEDA" msg overview-open > /dev/null
"$ANDROMEDA" settle
printf R > "$ANDROMEDA_RUNTIME_DIR/idle.control"
await_lines "$IDLE_LOG" 'repainted.*' 1
"$ANDROMEDA" msg overview-close > /dev/null

"$BACKGROUND_CLIENT" busy > "$LOG" 2>&1 &
await_events "$LOG" mapped 1
"$ANDROMEDA" msg overview-open > /dev/null
await_lines "$LOG" 'frame.*' $(($(events "$LOG" frame) + 5))
commits() { "$ANDROMEDA" output-commits --json | jq -r '."HEADLESS-1" // .ok."HEADLESS-1"'; }
frames=$(events "$LOG" frame)
drawn=$(commits)
await_lines "$LOG" 'frame.*' $((frames + 40))
frames=$(($(events "$LOG" frame) - frames))
drawn=$(($(commits) - drawn))
if ((frames > drawn * 3 / 2 + 5)); then
  echo "the client drew $frames frames while the display showed $drawn"
  exit 1
fi
