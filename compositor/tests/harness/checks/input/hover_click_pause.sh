#!/usr/bin/env bash
# input.accessibility.hover_click: a choice picked twice stays, a click by hand and the pause stop the count, and the
# panel still takes a rest while paused.
# harness: keyboard=none
set -euo pipefail

source "$(dirname "$ANDROMEDA_HARNESS_LIB")/hover_click.sh"

pointer_hold 1280 720 move 640 360 -- \
  move 700 300 mark sticky1 hold \
  move 700 400 mark sticky2 hold \
  move 600 200 click "$BTN_LEFT" mark hand hold \
  move 300 300 mark paused hold \
  move 1260 360 mark panel hold \
  move 1260 300 mark paused_panel hold \
  move 300 500 mark paused_window hold

setting hover_click_delay 400
setting hover_click true
await_state 1 0 0 0 "turned on"

shell "hover-pick 1"
shell "hover-pick 1"
await_state 1 1 1 0 "right chosen twice"
pointer_step sticky1
await_buttons "${BTN_RIGHT}p ${BTN_RIGHT}r " "a sticky rest"
pointer_step sticky2
await_buttons "${BTN_RIGHT}p ${BTN_RIGHT}r " "a second sticky rest"
shell "hover-pick 0"
await_state 1 0 0 0 "left chosen"

pointer_step hand
await_buttons "${BTN_LEFT}p ${BTN_LEFT}r " "a click by hand"
still_nothing "a rest after a click by hand"

shell "hover-pick 4"
await_state 1 0 0 1 "paused"
pointer_step paused
still_nothing "a rest while paused"

shell hover-panel
await_events "$SHELL_LOG" hover-panel 1 "the panel"
shell "hover-pick 3"
shell "hover-pick 4"
await_state 1 3 0 1 "drag chosen and paused"
pointer_step panel
await_events "$SHELL_LOG" "panel-button code=$BTN_LEFT state=0" 1 "a rest on the panel while paused"
await_state 1 3 0 1 "a rest on the panel uses no choice"
shell "hover-pick 4"
await_state 1 3 0 0 "resumed"
pointer_step paused_panel
await_events "$SHELL_LOG" "panel-button code=$BTN_LEFT state=0" 2 "a rest on the panel"
await_state 1 3 0 0 "a second rest on the panel"
shell "hover-pick 4"
await_state 1 3 0 1 "paused again"
pointer_step paused_window
still_nothing "a rest off the panel while paused"
shell hover-panel-close
shell "hover-pick 4"
await_state 1 3 0 0 "the choice and the pause outlast the panel"
shell "hover-pick 4"
await_state 1 3 0 1 "paused once more"
# A shell that goes takes its choice and pause along; the next one hears that on bind.
kill %?shell-events
DESKTOP_CLIENT_SHELL_VERSION=14 "$DESKTOP" shell-events < /dev/null > "$SHELL_LOG" 2>&1 &
await_state 1 0 0 0 "the shell gone"
echo "a kept choice repeats, the hand and the pause stop the count, and the panel still takes a rest"
