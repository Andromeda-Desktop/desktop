#!/usr/bin/env bash
# What asked for the keyboard under the login picture has it when the picture leaves: a window on the screen without the
# pointer, one whose picture a mode change drops, and a panel with on-demand keyboard. A hot corner under the picture
# does nothing.
# harness: outputs=2
set -euo pipefail

source "$ANDROMEDA_HARNESS_LIB"

readonly OBSERVER="${ANDROMEDA_SEAT_LOG_CLIENT:-./build-debug/tests/seat-log-client}"
readonly LAYER_CLIENT="${ANDROMEDA_LAYER_CLIENT:-./build-debug/tests/layer-client}"
readonly NEAR_LOG="$ANDROMEDA_RUNTIME_DIR/before-near.log"
readonly FAR_LOG="$ANDROMEDA_RUNTIME_DIR/before-far.log"
readonly MODE_LOG="$ANDROMEDA_RUNTIME_DIR/before-mode.log"
readonly PANEL_LOG="$ANDROMEDA_RUNTIME_DIR/before-panel.log"
readonly MARK="$ANDROMEDA_RUNTIME_DIR/before-corner"

picture() { "$ANDROMEDA" login-picture-test "$1" > /dev/null; }
enters() { grep -c '^keyboard-enter' "$1" || true; }

: > "$MARK"
cat >> "$ANDROMEDA_CONFIG" <<CONFIG
[animation]
enabled = false
[input.focus]
follows_mouse = false
[output.HEADLESS-1]
position = [0, 0]
scale = 1
[output.HEADLESS-2]
position = [1280, 0]
scale = 1
[hot_corners.top_left]
enabled = true
delay_ms = 0
action = "spawn:echo ran >> $MARK"
[[window_rule]]
match.title = "^before-near"
default_output = "HEADLESS-1"
[[window_rule]]
match.title = "^before-far$"
default_output = "HEADLESS-2"
CONFIG
"$ANDROMEDA" msg config-reload > /dev/null

"$ANDROMEDA_POINTER_CLIENT" 2560 720 mod none pause 60000 > /dev/null 2>&1 &
"$ANDROMEDA_POINTER_CLIENT" 2560 720 move 640 360
"$OBSERVER" before-near > "$NEAR_LOG" 2>&1 &
await_lines "$NEAR_LOG" keyboard-enter 1

picture hold
near=$(enters "$NEAR_LOG")
"$OBSERVER" before-far > "$FAR_LOG" 2>&1 &
await_active before-far
"$ANDROMEDA_POINTER_CLIENT" 2560 720 move 1 1
"$ANDROMEDA" msg config-reload > /dev/null
"$ANDROMEDA" settle
if [[ -s $MARK ]]; then
  echo "a hot corner ran under the login picture"
  exit 1
fi
"$ANDROMEDA_POINTER_CLIENT" 2560 720 move 640 360
picture show
await_lines "$FAR_LOG" keyboard-enter 1
"$ANDROMEDA" settle
if (($(enters "$NEAR_LOG") != near)); then
  echo "the window under the pointer took the keyboard from the one that opened last"
  exit 1
fi

# A mode change drops the picture in the middle of its commit, and an output change gives the keyboard to the pointer's
# screen.
picture hold
near=$(enters "$NEAR_LOG")
"$OBSERVER" before-near-mode > "$MODE_LOG" 2>&1 &
await_active before-near-mode
"$ANDROMEDA" settle
if (($(enters "$MODE_LOG") != 0)); then
  echo "a window got the keyboard under the login picture"
  exit 1
fi
sed -i 's/^scale = 1$/scale = 1\nmode = "1280x800"/' "$ANDROMEDA_CONFIG"
"$ANDROMEDA" msg config-reload > /dev/null
await_lines "$MODE_LOG" keyboard-enter 1
"$ANDROMEDA" settle
if (($(enters "$NEAR_LOG") != near)); then
  echo "after a mode change an older window took the keyboard"
  exit 1
fi

picture hold
"$LAYER_CLIENT" HEADLESS-1 40 keyboard=on-demand > "$PANEL_LOG" 2>&1 &
panel_mapped() { "$ANDROMEDA" layers --json | jq -e 'any(.[]; .mapped and .keyboard_interactivity == "on_demand")' > /dev/null; }
await_until 60 0.1 panel_mapped || { echo "the panel never mapped: $("$ANDROMEDA" layers --json)"; exit 1; }
"$ANDROMEDA" settle
if (($(enters "$PANEL_LOG") != 0)); then
  echo "a panel got the keyboard under the login picture"
  exit 1
fi
picture show
await_lines "$PANEL_LOG" keyboard-enter 1

echo "what asked for the keyboard under the login picture has it afterwards"
