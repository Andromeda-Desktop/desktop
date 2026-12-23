#!/usr/bin/env bash
# A focused scratchpad stays on top when the workspace changes to one with a fullscreen window, and its window is drawn
# above the pad's own dim while it is dragged there.
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"

cat >> "$ANDROMEDA_CONFIG" <<'CONFIG'
[animation]
enabled = false
[animation.scratchpad]
dim = 0.5
[input.focus]
follows_mouse = false
[[scratchpad]]
name = "test"
[[window_rule]]
match.title = "^pad$"
default_scratchpad = "test"
CONFIG
"$ANDROMEDA" msg config-reload > /dev/null
readonly SHOT="$ANDROMEDA_RUNTIME_DIR/shot.png"
open() {
  FILL_COLOR=$2 FOLLOW_CONFIGURES=1 "$ANDROMEDA_UNMAP_CLIENT" "$1" 400 300 > "$ANDROMEDA_RUNTIME_DIR/$1.log" 2>&1 &
  await_events "$ANDROMEDA_RUNTIME_DIR/$1.log" mapped 1
}
# A dragged window is drawn at 75 % opacity; under the dim its green falls below 0.4.
green() { grim "$SHOT"; "$ANDROMEDA_PIXEL_PROBE" "$SHOT" count 'g > 0.6 && r < 0.3 && b < 0.1'; }
visible() { "$ANDROMEDA" windows --json | jq -r --arg t "$1" '.[] | select(.title == $t) | .visible'; }

open game 0xFFFF0000
"$ANDROMEDA" msg window-toggle-fullscreen > /dev/null
"$ANDROMEDA" msg workspace-switch:2 > /dev/null
open pad 0xFF00FF00
[[ $(visible pad) == true ]] || "$ANDROMEDA" msg scratchpad-toggle:test > /dev/null
"$ANDROMEDA" settle
shown=$(green)
((shown > 50000)) && [[ $(visible game) == false ]] \
  || { echo "setup: the scratchpad shows $shown pixels, game visible: $(visible game)"; exit 1; }

"$ANDROMEDA" msg workspace-switch:1 > /dev/null
"$ANDROMEDA" settle
[[ $(visible game) == true ]] || { echo "setup: the fullscreen window is not on show"; exit 1; }
switched=$(green)
if ((switched < shown)); then
  echo "after the switch the fullscreen window covers the focused scratchpad: $switched of $shown pixels"
  exit 1
fi

read -r x y < <("$ANDROMEDA" windows --json | jq -r '.[] | select(.title == "pad") | "\(.x + .w / 2 | round) \(.y + .h / 2 | round)"')
pointer_hold 1280 720 move "$x" "$y" mod logo press 272 move $((x + 20)) "$y" move $((x + 40)) "$y" -- release 272 mod none
"$ANDROMEDA" settle
dragged=$(green)
pointer_release
if ((dragged < shown * 95 / 100)); then
  echo "the dragged scratchpad window is under its own dim: $dragged of $shown pixels"
  exit 1
fi
