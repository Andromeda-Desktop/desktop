#!/usr/bin/env bash
# A scratchpad shown over a fullscreen window is on top while it has the keyboard, and hiding it gives both back.
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"

cat >> "$ANDROMEDA_CONFIG" <<'CONFIG'
[animation]
enabled = false
[input.focus]
follows_mouse = false
[[scratchpad]]
name = "test"
[[window_rule]]
match.title = "^pad$"
default_scratchpad = "test"
CONFIG
"$ANDROMEDA" msg config-reload > /dev/null
readonly PAD="$ANDROMEDA_RUNTIME_DIR/pad.log" GAME="$ANDROMEDA_RUNTIME_DIR/game.log" SHOT="$ANDROMEDA_RUNTIME_DIR/shot.png"
"$ANDROMEDA_SEAT_LOG_CLIENT" pad > "$PAD" 2>&1 &
for _ in $(seq 60); do
  [[ $("$ANDROMEDA" windows --json | jq length) == 1 ]] && break
  sleep 0.05
done
FILL_COLOR=0xFFFF0000 FOLLOW_CONFIGURES=1 "$ANDROMEDA_UNMAP_CLIENT" game 400 300 > "$GAME" 2>&1 &
await_events "$GAME" mapped 1
"$ANDROMEDA" msg window-toggle-fullscreen > /dev/null
"$ANDROMEDA" settle
center() { grim "$SHOT"; "$ANDROMEDA_PIXEL_PROBE" "$SHOT" pixel 640 360; }
[[ $(center) == "255 0 0" ]] || { echo "setup: the game does not cover the output: $(center)"; exit 1; }

"$ANDROMEDA" msg scratchpad-toggle:test > /dev/null
"$ANDROMEDA" settle
await_events "$PAD" keyboard-enter 1
[[ $(center) != "255 0 0" ]] || { echo "the scratchpad has the keyboard but the game covers it"; exit 1; }

"$ANDROMEDA" msg scratchpad-toggle:test > /dev/null
"$ANDROMEDA" settle
await_events "$PAD" keyboard-leave 1
[[ $(center) == "255 0 0" ]] || { echo "the hidden scratchpad left something over the game: $(center)"; exit 1; }
