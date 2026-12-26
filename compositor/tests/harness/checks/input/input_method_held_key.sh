#!/usr/bin/env bash
# A key goes down in an app without an input method, and an input method then takes the keyboard. The release belongs to
# the app, or the key repeats there; keys pressed after that go to the input method with their releases.
# harness: keyboard=none
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"

readonly KEY_A=30 KEY_B=48
readonly WINDOW_LOG="$ANDROMEDA_RUNTIME_DIR/window.log" METHOD_LOG="$ANDROMEDA_RUNTIME_DIR/method.log"
readonly DRIVER_LOG="$ANDROMEDA_RUNTIME_DIR/driver.log"

"$ANDROMEDA_SEAT_LOG_CLIENT" typing > "$WINDOW_LOG" 2>&1 &
await_active typing
coproc DRIVER {
  "$ANDROMEDA_POINTER_CLIENT" 1280 720 keyboard-only mod none mark ready hold \
    key-press "$KEY_A" mark held hold key-release "$KEY_A" tap "$KEY_B" mark done > "$DRIVER_LOG" 2>&1
}
readonly DRIVER_PID DRIVER_INPUT=${DRIVER[1]}
await_log_count "$DRIVER_LOG" '^ready$'
printf '\n' >&"$DRIVER_INPUT"
await_log_count "$DRIVER_LOG" '^held$'
await_log_count "$WINDOW_LOG" "keyboard-key code=$KEY_A state=pressed"
"$ANDROMEDA_INPUT_METHOD_CLIENT" listen-only > "$METHOD_LOG" 2>&1 &
await_log_count "$METHOD_LOG" '^grabbed$'
printf '\n' >&"$DRIVER_INPUT"
await_log_count "$DRIVER_LOG" '^done$'
await_log_count "$METHOD_LOG" "^key code=$KEY_B state=0"
grep -q "keyboard-key code=$KEY_A state=released" "$WINDOW_LOG" \
  || { echo "the held key was never released in the app: $(tr '\n' '|' < "$WINDOW_LOG")"; exit 1; }
if grep -q "code=$KEY_A " "$METHOD_LOG"; then
  echo "the input method got a release without its press: $(tr '\n' '|' < "$METHOD_LOG")"
  exit 1
fi
if grep -q "code=$KEY_B " "$WINDOW_LOG"; then
  echo "a key of the input method reached the app: $(tr '\n' '|' < "$WINDOW_LOG")"
  exit 1
fi
echo "a key held into an input method's grab is released in the app that got it"
