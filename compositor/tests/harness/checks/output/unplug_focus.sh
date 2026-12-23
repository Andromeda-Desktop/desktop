#!/usr/bin/env bash
# harness: outputs=2
# Unplugging the monitor with the focused window moves the keyboard to a window that is still on screen, and back when
# the monitor returns.
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"

left() { "$ANDROMEDA" outputs | awk -v n="$1" '$1 == n {f = 1; next} f && /Position:/ {split($2, p, ","); print p[1]; exit}'; }
for output in HEADLESS-1 HEADLESS-2; do
  "$ANDROMEDA_POINTER_CLIENT" 2560 720 move $(($(left "$output") + 640)) 360 mod none
  "$ANDROMEDA_SEAT_LOG_CLIENT" "on-$output" > "$ANDROMEDA_RUNTIME_DIR/$output.log" 2>&1 &
  await_events "$ANDROMEDA_RUNTIME_DIR/$output.log" keyboard-enter 1
done
"$ANDROMEDA" output-destroy HEADLESS-2 > /dev/null
await_events "$ANDROMEDA_RUNTIME_DIR/HEADLESS-1.log" keyboard-enter 2 "the window on the remaining monitor"

# The window gets the keyboard back with its monitor, as after a brief loss of signal.
"$ANDROMEDA" output-create HEADLESS-2 > /dev/null
await_events "$ANDROMEDA_RUNTIME_DIR/HEADLESS-2.log" keyboard-enter 2 "the window whose monitor came back"
