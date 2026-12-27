#!/usr/bin/env bash
# Escape calls off a drag with the button still held: the source hears it was cancelled, the key reaches no window, and
# the next Escape goes to the focused window again.
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"

readonly KEY_ESC=1
readonly LEFT_BUTTON=272
readonly WINDOW_LOG="$ANDROMEDA_RUNTIME_DIR/escape-window.log"
readonly DRAG_LOG="$ANDROMEDA_RUNTIME_DIR/escape-drag.log"

"$ANDROMEDA_SEAT_LOG_CLIENT" escape-window > "$WINDOW_LOG" 2>&1 &
WINDOW_PID=$!
await_count 1
await_lines "$WINDOW_LOG" keyboard-enter 1

"$ANDROMEDA_DRAG_CLIENT" > "$DRAG_LOG" 2>&1 &
DRAG_PID=$!
await_lines "$DRAG_LOG" 'ready$' 1

escapes() { events "$WINDOW_LOG" "keyboard-key code=$KEY_ESC state=pressed"; }

pointer_hold 1280 720 move 32 32 press "$LEFT_BUTTON" move 640 360 -- release "$LEFT_BUTTON"
await_lines "$DRAG_LOG" 'drag-started$' 1
"$ANDROMEDA_POINTER_CLIENT" 1280 720 keyboard-only tap "$KEY_ESC" > /dev/null
await_lines "$DRAG_LOG" 'drag-cancelled$' 1
if (($(escapes) != 0)); then
  echo "the Escape that cancelled the drag also reached the window: $(< "$WINDOW_LOG")"
  exit 1
fi
wait "$DRAG_PID"
pointer_release

"$ANDROMEDA_POINTER_CLIENT" 1280 720 keyboard-only tap "$KEY_ESC" > /dev/null
await_lines "$WINDOW_LOG" "keyboard-key code=$KEY_ESC state=pressed" 1

kill "$WINDOW_PID"
wait "$WINDOW_PID" 2>/dev/null || true
echo "Escape cancels a drag and is an ordinary key again after it"
