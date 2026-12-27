#!/usr/bin/env bash
# harness: xwayland=true
# Caps Lock lets go when it is pressed: with keys that overlap, as in fast typing, a Wayland window reads "Hello" and an
# X11 window gets the Lock modifier for the first letter only. The state the shell shows follows.
set -euo pipefail

source "$ANDROMEDA_HARNESS_LIB"

readonly KEY_E=18 KEY_O=24 KEY_H=35 KEY_L=38 KEY_CAPSLOCK=58
readonly OBSERVER="${ANDROMEDA_SEAT_LOG_CLIENT:-./build-debug/tests/seat-log-client}"
readonly X_CLIENT="${ANDROMEDA_XWAYLAND_FOCUS_CLIENT:-./build-debug/tests/xwayland-focus-client}"
readonly LOG="$ANDROMEDA_RUNTIME_DIR/caps-window.log"
readonly X_LOG="$ANDROMEDA_RUNTIME_DIR/caps-x11.log"

key() { "$ANDROMEDA" seat-key-test "$1" "$2" > /dev/null; }
# Every key goes down before the one before it comes up.
fast_hello() {
  key tap $KEY_CAPSLOCK
  key press $KEY_H
  key press $KEY_CAPSLOCK
  key release $KEY_H
  key press $KEY_E
  key release $KEY_CAPSLOCK
  key release $KEY_E
  key tap $KEY_L
  key tap $KEY_L
  key tap $KEY_O
}

LOG_TYPED_TEXT=1 LOG_MODIFIERS=1 "$OBSERVER" caps-window > "$LOG" 2>&1 &
await_active caps-window
fast_hello
await_events "$LOG" "keyboard-key code=$KEY_O state=released" 1 "the last key in the Wayland window"
typed=$(sed -n "s/^typed '\(.*\)'$/\1/p" "$LOG" | tr -d '\n')
if [[ $typed != Hello ]]; then
  echo "the Wayland window read '$typed': $(tr '\n' '|' < "$LOG")"
  exit 1
fi

sleep 100 | LOG_MODIFIERS=1 "$X_CLIENT" caps-x11 > "$X_LOG" 2>&1 & # real time: only keeps the client's input open
await_active caps-x11
await_events "$X_LOG" "focus in" 1 "X11 focus"
fast_hello
await_events "$X_LOG" "key window=.* code=$((KEY_O + 8)) state=released" 1 "the last key in the X11 window"
# An X11 key event carries the modifiers from before it; Lock is 2. Only the first press of each key counts: on a slow
# computer the X server repeats a held one.
letters=$(awk '/^key / { split($4, state, "=") }
  /^key-modifiers/ && state[2] == "pressed" {
    split($2, code, "="); split($3, before, "=")
    if (code[2] - 8 != 58 && !seen[code[2]]++) printf "%d:%d ", code[2] - 8, int(before[2] / 2) % 2
  }' "$X_LOG")
if [[ $letters != "$KEY_H:1 $KEY_E:0 $KEY_L:0 $KEY_O:0 " ]]; then
  echo "the X11 window got (key:Lock) $letters: $(tr '\n' '|' < "$X_LOG")"
  exit 1
fi
echo "fast typing over Caps Lock gives one capital in a Wayland and in an X11 window"
