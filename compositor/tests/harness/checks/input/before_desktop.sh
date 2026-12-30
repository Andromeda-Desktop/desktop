#!/usr/bin/env bash
# While the login screen's last picture covers the desktop, the pointer moves and nothing else happens: what somebody
# types there can be the rest of a password. A key or button held across the change stays with nobody, its release too,
# also with slow keys on, whose delay ends after the change.
# harness: keyboard=none
set -euo pipefail

source "$ANDROMEDA_HARNESS_LIB"

readonly KEY_A=30 KEY_B=48 KEY_C=46 KEY_T=20 KEY_LEFTSHIFT=42 KEY_LEFTMETA=125 BTN_LEFT=272
readonly OBSERVER="${ANDROMEDA_SEAT_LOG_CLIENT:-./build-debug/tests/seat-log-client}"
readonly DESKTOP=${ANDROMEDA_DESKTOP_CLIENT:-./build-debug/tests/desktop-client}
readonly SAVED=$(dirname "$ANDROMEDA_CONFIG")/settings.toml
readonly LOG="$ANDROMEDA_RUNTIME_DIR/before-window.log"
readonly LATE_LOG="$ANDROMEDA_RUNTIME_DIR/before-late.log"
readonly MARK="$ANDROMEDA_RUNTIME_DIR/before-bind"
trap 'rm -f "$SAVED"' EXIT

key() { "$ANDROMEDA" seat-key-test "$1" "$2" > /dev/null; }
picture() { "$ANDROMEDA" login-picture-test "$1" > /dev/null; }
input_lines() { grep -cE '^(keyboard-key|keyboard-modifiers|pointer-)' "$1" || true; }

: > "$MARK"
cat >> "$ANDROMEDA_CONFIG" <<CONFIG

[keybinds]
"Mod+T" = "spawn:echo ran >> $MARK"
CONFIG
"$ANDROMEDA" msg config-reload > /dev/null

LOG_MODIFIERS=1 LOG_POINTER_INPUT=1 "$OBSERVER" before-window > "$LOG" 2>&1 &
await_active before-window
# The positive control, which also makes the seat's keyboard.
key tap "$KEY_A"
await_lines "$LOG" "keyboard-key code=$KEY_A state=released" 1

picture hold
"$ANDROMEDA" settle
before=$(input_lines "$LOG")
key press "$KEY_LEFTSHIFT"
key tap "$KEY_A"
key release "$KEY_LEFTSHIFT"
key press "$KEY_LEFTMETA"
key tap "$KEY_T"
key release "$KEY_LEFTMETA"
key press "$KEY_B"
LOG_MODIFIERS=1 "$OBSERVER" before-late > "$LATE_LOG" 2>&1 &
await_active before-late
pointer_hold 1280 720 move 640 360 notch 1 press "$BTN_LEFT" -- release "$BTN_LEFT" move 650 370 click "$BTN_LEFT"
"$ANDROMEDA" settle
if (($(input_lines "$LOG") != before)) || (($(input_lines "$LATE_LOG") != 0)); then
  echo "input reached a window under the login picture: $(tail -n 6 "$LOG" | tr '\n' '|') / $(tr '\n' '|' < "$LATE_LOG")"
  exit 1
fi
if [[ -s $MARK ]]; then
  echo "a shortcut ran under the login picture"
  exit 1
fi

picture show
# The window that opened under the picture gets the keyboard now, and its enter lists no key held since then.
await_lines "$LATE_LOG" "keyboard-enter" 1
if grep '^keyboard-enter' "$LATE_LOG" | grep -qv 'keys=0'; then
  echo "a window that opened under the login picture was handed a held key: $(grep '^keyboard-enter' "$LATE_LOG")"
  exit 1
fi
key release "$KEY_B"
key tap "$KEY_C"
await_lines "$LATE_LOG" "keyboard-key code=$KEY_C state=released" 1
if grep -q "^keyboard-key code=$KEY_B" "$LATE_LOG"; then
  echo "a key held since the login screen reached a window: $(grep "^keyboard-key code=$KEY_B" "$LATE_LOG")"
  exit 1
fi
# The held button's release comes first; only the click after it is the window's.
pointer_release
buttons() { cat "$LOG" "$LATE_LOG" | grep "^pointer-button code=$BTN_LEFT" | tr '\n' '|'; }
await_until 60 0.1 eval '[[ $(buttons) == *released* ]]'
readonly CLICK="pointer-button code=$BTN_LEFT state=pressed|pointer-button code=$BTN_LEFT state=released|"
if [[ $(buttons) != "$CLICK" ]]; then
  echo "after the change the windows saw $(buttons), expected $CLICK"
  exit 1
fi

# With slow keys a press waits before it counts: one from under the picture must not come out after it.
"$DESKTOP" settings-set input.accessibility.slow_keys true
await_until 60 0.1 eval '[[ $("$DESKTOP" settings-state) == *input.accessibility.slow_keys=true* ]]'
"$ANDROMEDA" settle
picture hold
key press "$KEY_B"
picture show
# A later key waits the same delay, so B's would have ended before it.
seen=$(grep -c "^keyboard-key code=$KEY_C state=pressed" "$LATE_LOG" || true)
key press "$KEY_C"
await_lines "$LATE_LOG" "keyboard-key code=$KEY_C state=pressed" "$((seen + 1))"
key release "$KEY_C"
key release "$KEY_B"
"$ANDROMEDA" settle
if grep -q "^keyboard-key code=$KEY_B" "$LATE_LOG" "$LOG"; then
  echo "slow keys let a key from under the login picture through"
  exit 1
fi

echo "under the login picture only the pointer moves; no key or button reaches a window or a shortcut"
