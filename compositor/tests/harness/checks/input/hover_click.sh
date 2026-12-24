#!/usr/bin/env bash
# input.accessibility.hover_click: a resting pointer clicks once, and the panel's choice makes it a right click, a
# double click or a drag.
# harness: keyboard=none
set -euo pipefail

source "$(dirname "$ANDROMEDA_HARNESS_LIB")/hover_click.sh"

pointer_hold 1280 720 move 640 360 -- \
  move 600 360 mark rest hold \
  move 604 360 mark wiggle hold \
  move 700 360 mark right hold \
  move 500 360 mark double hold \
  move 400 300 mark press hold \
  move 800 400 mark release hold

setting hover_click_delay 400
setting hover_click true
await_state 1 0 0 0 "turned on"
still_nothing "turned on under a resting pointer"

pointer_step rest
await_buttons "${BTN_LEFT}p ${BTN_LEFT}r " "a rest"
pointer_step wiggle
still_nothing "a move within the rest radius"

shell "hover-pick 1"
await_state 1 1 0 0 "right chosen"
pointer_step right
await_buttons "${BTN_RIGHT}p ${BTN_RIGHT}r " "a right rest"
await_state 1 0 0 0 "after the right click"

shell "hover-pick 2"
await_state 1 2 0 0 "double chosen"
pointer_step double
await_buttons "${BTN_LEFT}p ${BTN_LEFT}r ${BTN_LEFT}p ${BTN_LEFT}r " "a double rest"

shell "hover-pick 3"
await_state 1 3 0 0 "drag chosen"
pointer_step press
await_buttons "${BTN_LEFT}p " "the first rest of a drag"
still_nothing "a drag whose pointer rests where it pressed"
from=$(wc -l < "$LOG")
pointer_step release
await_buttons "${BTN_LEFT}r " "the second rest of a drag"
if ! tail -n +"$((from + 1))" "$LOG" | awk '/^pointer-motion/ { moved = 1 } /^pointer-button/ { exit !moved }'; then
  echo "the drag let go before the window saw it move"
  exit 1
fi
await_state 1 0 0 0 "after the drag"
echo "a resting pointer clicks once, and right clicks, double clicks and drags when the panel says so"
