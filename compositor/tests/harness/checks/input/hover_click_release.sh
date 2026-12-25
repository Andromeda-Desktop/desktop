#!/usr/bin/env bash
# input.accessibility.hover_click: no button stays down after off, lock or unplug, and on the lock screen a rest is a
# left click.
# harness: keyboard=none
set -euo pipefail

source "$(dirname "$ANDROMEDA_HARNESS_LIB")/hover_click.sh"

readonly LOCK_LOG="$ANDROMEDA_RUNTIME_DIR/hover-lock.log"
readonly LOCK_FIFO="$ANDROMEDA_RUNTIME_DIR/hover-lock-control"

pointer_hold 1280 720 move 640 360 -- \
  move 500 500 mark off_press hold \
  move 600 500 mark lock_press hold \
  move 700 500 mark locked hold \
  move 800 500 mark unplug_press hold

setting hover_click_delay 400
setting hover_click true
await_state 1 0 0 0 "turned on"

# Off lets go of a drag.
shell "hover-pick 3"
pointer_step off_press
await_buttons "${BTN_LEFT}p " "a drag before off"
setting hover_click false
await_buttons "${BTN_LEFT}r " "off under a drag"
await_state 0 0 0 0 "turned off"
setting hover_click true

# Lock lets go of a drag; on the lock screen a rest is a left click whatever was chosen.
shell "hover-pick 3"
pointer_step lock_press
await_buttons "${BTN_LEFT}p " "a drag before the lock"
shell "hover-pick 1"
await_buttons "${BTN_LEFT}r " "another choice under a drag"
shell "hover-pick 3"
await_state 1 3 0 0 "drag chosen before the lock"
mkfifo "$LOCK_FIFO"
exec {lock_fd}<> "$LOCK_FIFO"
LOG_LOCK_INPUT=1 "$ANDROMEDA_LOCK_CLIENT" <&"$lock_fd" > "$LOCK_LOG" 2>&1 &
lock_pid=$!
await_events "$LOCK_LOG" locked 1 "the lock"
await_state 1 0 0 0 "locked"
pointer_step locked
await_events "$LOCK_LOG" "pointer-button code=$BTN_LEFT state=released" 1 "a rest on the lock screen"
if [[ $(buttons "$LOCK_LOG") != "${BTN_LEFT}p ${BTN_LEFT}r " ]]; then
  echo "the lock screen saw '$(buttons "$LOCK_LOG")'"
  exit 1
fi
echo unlock >&"$lock_fd"
wait "$lock_pid"
await_active hover-window
await_buttons "" "unlocking"

# The lock takes a running drag's button away, and unplugging the pointer does too.
shell "hover-pick 3"
pointer_step unplug_press
await_buttons "${BTN_LEFT}p " "a drag before the unplug"
kill "$POINTER_HOLD_PID"
wait "$POINTER_HOLD_PID" 2> /dev/null || true
exec {POINTER_HOLD_FD}>&-
await_buttons "${BTN_LEFT}r " "unplugged under a drag"
echo "off, lock and unplug leave no button down"
