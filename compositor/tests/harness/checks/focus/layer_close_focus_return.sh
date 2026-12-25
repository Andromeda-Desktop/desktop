#!/usr/bin/env bash
# harness: outputs=2
# Closing a layer surface gives the keyboard back to the window it took it from, also while the pointer rests on a
# screen that shows no window. A window focused while the layer is open gets the keyboard instead.
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"

readonly POINTER="${ANDROMEDA_POINTER_CLIENT:-./build-debug/tests/pointer-client}"
readonly OBSERVER="${ANDROMEDA_SEAT_LOG_CLIENT:-./build-debug/tests/seat-log-client}"
readonly LAYER_CLIENT="${ANDROMEDA_LAYER_CLIENT:-./build-debug/tests/layer-client}"
readonly FIRST_LOG="$ANDROMEDA_RUNTIME_DIR/layer-return-first.log"
readonly SECOND_LOG="$ANDROMEDA_RUNTIME_DIR/layer-return-second.log"
readonly KEYBOARD_LOG="$ANDROMEDA_RUNTIME_DIR/layer-return-keyboard.log"

if [[ ! -x $POINTER || ! -x $OBSERVER || ! -x $LAYER_CLIENT ]]; then
  echo "layer focus helpers are not available"
  exit 1
fi

read -r EXTENT_W EXTENT_H < <(
  "$ANDROMEDA" outputs --json \
    | jq -r '"\(map(.position.x + .logical_size.width) | max) \(map(.position.y + .logical_size.height) | max)"'
)

# The headless seat has no keyboard until a virtual one appears, and this connection owns it for the whole check.
"$POINTER" "$EXTENT_W" "$EXTENT_H" mod none pause 60000 > "$KEYBOARD_LOG" 2>&1 &

"$OBSERVER" layer-return-second > "$SECOND_LOG" 2>&1 &
await_window layer-return-second
"$OBSERVER" layer-return-first > "$FIRST_LOG" 2>&1 &
await_window layer-return-first
await_active layer-return-first

second_id=$(window_by_title layer-return-second | jq -r .id)
home=$(window_by_title layer-return-first | jq -r .output)
read -r empty empty_x empty_y < <(
  "$ANDROMEDA" outputs --json | jq -r --arg home "$home" '.[] | select(.name != $home)
    | "\(.name) \(.position.x + (.logical_size.width / 2 | floor)) \(.position.y + (.logical_size.height / 2 | floor))"'
)

panel_pid=
panels=0
open_panel() { # keyboard mode
  panels=$((panels + 1))
  local log="$ANDROMEDA_RUNTIME_DIR/layer-return-panel-$panels.log"
  "$LAYER_CLIENT" "$empty" 40 "keyboard=$1" > "$log" 2>&1 &
  panel_pid=$!
  await_events "$log" keyboard-enter 1 "the panel"
}
close_panel() {
  kill "$panel_pid"
  wait "$panel_pid" 2> /dev/null || true
}

"$POINTER" "$EXTENT_W" "$EXTENT_H" move "$empty_x" "$empty_y"

for mode in exclusive on-demand; do
  enters=$(events "$FIRST_LOG" keyboard-enter)
  open_panel "$mode"
  close_panel
  await_events "$FIRST_LOG" keyboard-enter $((enters + 1)) "the window under a closed $mode layer"
  await_active layer-return-first
done

open_panel exclusive
"$ANDROMEDA" msg "window-focus:$second_id" > /dev/null
close_panel
await_events "$SECOND_LOG" keyboard-enter 2 "the window focused while the layer was open"
await_active layer-return-second

echo "a closed layer surface returns the keyboard to the window it took it from, or to the one focused meanwhile"
