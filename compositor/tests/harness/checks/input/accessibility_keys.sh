#!/usr/bin/env bash
# input.accessibility: sticky, slow, bounce and mouse keys on a hardware keyboard, the Shift gesture that turns sticky
# keys on, the state the shell hears, and that no key stays down when a feature changes under it.
# harness: keyboard=none
set -euo pipefail

source "$ANDROMEDA_HARNESS_LIB"

readonly KEY_LEFTCTRL=29 KEY_A=30 KEY_D=32 KEY_LEFTSHIFT=42 KEY_C=46 KEY_B=48 KEY_NUMLOCK=69 KEY_KPMINUS=74 \
  KEY_KP5=76 KEY_KP6=77 KEY_T=20 KEY_LEFTMETA=125 BTN_LEFT=272 BTN_RIGHT=273
readonly POINTER="${ANDROMEDA_POINTER_CLIENT:-./build-debug/tests/pointer-client}"
readonly OBSERVER="${ANDROMEDA_SEAT_LOG_CLIENT:-./build-debug/tests/seat-log-client}"
readonly DESKTOP=${ANDROMEDA_DESKTOP_CLIENT:-./build-debug/tests/desktop-client}
readonly SAVED=$(dirname "$ANDROMEDA_CONFIG")/settings.toml
readonly LOG="$ANDROMEDA_RUNTIME_DIR/a11y-window.log"
readonly SHELL_LOG="$ANDROMEDA_RUNTIME_DIR/a11y-shell.log"
readonly SHELL_FIFO="$ANDROMEDA_RUNTIME_DIR/a11y-shell-control"
readonly MARK="$ANDROMEDA_RUNTIME_DIR/a11y-bind"
trap 'rm -f "$SAVED"; "$ANDROMEDA" msg config-reload > /dev/null' EXIT

key() { "$ANDROMEDA" seat-key-test "$1" "$2" > /dev/null; }
tap() { key tap "$1"; }

setting() {
  "$DESKTOP" settings-set "input.accessibility.$1" "$2"
  await_setting "$1" "$2"
}
await_setting() {
  for _ in $(seq 60); do
    [[ $("$DESKTOP" settings-state | sed -n "s/^input\.accessibility\.$1=\([^ ]*\).*/\1/p") == "$2" ]] && return 0
    sleep 0.1
  done
  echo "input.accessibility.$1 never became $2"
  return 1
}

# Each key event after line $1 of the window log as "code state mask-at-that-moment", then "end <mask>".
stream() {
  awk -v from="$1" '
    /^keyboard-modifiers/ { split($2, d, "="); mask = d[2] }
    NR > from && /^keyboard-key/ { split($2, c, "="); split($3, s, "="); print c[2], s[2], mask + 0 }
    END { print "end", mask + 0 }
  ' "$LOG"
}
log_mark() { wc -l < "$LOG"; }
await_stream() {
  local from=$1 expected=$2 label=$3 got
  for _ in $(seq 60); do
    got=$(stream "$from")
    [[ $got == "$expected" ]] && return 0
    sleep 0.1
  done
  echo "$label: the window saw $(tr '\n' '|' <<< "$got"), expected $(tr '\n' '|' <<< "$expected")"
  exit 1
}
await_new() {
  local from=$1 pattern=$2 label=$3
  for _ in $(seq 60); do
    tail -n +"$((from + 1))" "$LOG" | grep -q "^$pattern" && return 0
    sleep 0.05
  done
  echo "$label: no '$pattern' in: $(tail -n +"$((from + 1))" "$LOG" | tr '\n' '|')"
  exit 1
}

: > "$MARK"
cat >> "$ANDROMEDA_CONFIG" <<EOF

[keybinds]
"Mod+T" = "spawn:echo ran >> $MARK"
EOF
"$ANDROMEDA" msg config-reload > /dev/null

LOG_MODIFIERS=1 LOG_POINTER_INPUT=1 "$OBSERVER" a11y-window > "$LOG" 2>&1 &
await_active a11y-window
mkfifo "$SHELL_FIFO"
exec {shell_fd}<> "$SHELL_FIFO"
DESKTOP_CLIENT_SHELL_VERSION=14 "$DESKTOP" shell-events <&"$shell_fd" > "$SHELL_LOG" 2>&1 &
await_events "$SHELL_LOG" ready 1 "the shell stand-in"

# Standard keymap masks: Shift 1, Control 4, Super 64.
ctrl_c=$(printf '%s\n' "$KEY_LEFTCTRL pressed 0" "$KEY_C pressed 4" "$KEY_C released 4" "$KEY_LEFTCTRL released 4" "end 0")
ctrl_c_by_hand() {
  local from
  from=$(log_mark)
  key press "$KEY_LEFTCTRL"
  tap "$KEY_C"
  key release "$KEY_LEFTCTRL"
  await_stream "$from" "$ctrl_c" "$1"
}

# Everything off, with and without the gesture watcher: the stream of a plain keyboard.
ctrl_c_by_hand "defaults"
setting accessibility_shortcuts false
ctrl_c_by_hand "everything off"
setting accessibility_shortcuts true

# The gesture: five lone Shift taps. A window that inhibits shortcuts keeps them.
INHIBIT_SHORTCUTS=1 "$OBSERVER" a11y-inhibitor > "$ANDROMEDA_RUNTIME_DIR/a11y-inhibitor.log" 2>&1 &
inhibitor=$!
await_events "$ANDROMEDA_RUNTIME_DIR/a11y-inhibitor.log" "shortcuts-inhibitor active" 1 "the inhibitor"
for _ in 1 2 3 4 5; do tap "$KEY_LEFTSHIFT"; done
"$ANDROMEDA" settle
await_setting sticky_keys false
if grep -q '^accessibility-toggled' "$SHELL_LOG"; then
  echo "five Shift taps toggled under a shortcuts inhibitor"
  exit 1
fi
kill "$inhibitor"
wait "$inhibitor" 2> /dev/null || true
await_active a11y-window
for _ in 1 2 3 4 5; do tap "$KEY_LEFTSHIFT"; done
await_events "$SHELL_LOG" "accessibility-toggled feature=1 enabled=1" 1 "the shell"
await_setting sticky_keys true
await_events "$SHELL_LOG" "accessibility features=1 latched=0 locked=0" 1 "the shell"

# Sticky Super, then T: the bind runs and T reaches no window.
from=$(log_mark)
tap "$KEY_LEFTMETA"
await_events "$SHELL_LOG" "accessibility features=1 latched=16 locked=0" 1 "the shell"
tap "$KEY_T"
await_log_count "$MARK" ran 1
await_stream "$from" "$(printf '%s\n' "$KEY_LEFTMETA pressed 0" "$KEY_LEFTMETA released 64" "end 0")" "sticky Super+T"

# Ctrl latched, then C: the same stream as by hand.
from=$(log_mark)
tap "$KEY_LEFTCTRL"
tap "$KEY_C"
await_stream "$from" "$ctrl_c" "sticky Ctrl then C"

# Pressed twice it locks, a third time frees.
from=$(log_mark)
tap "$KEY_LEFTCTRL"
tap "$KEY_LEFTCTRL"
await_events "$SHELL_LOG" "accessibility features=1 latched=0 locked=2" 1 "the shell"
tap "$KEY_C"
tap "$KEY_C"
tap "$KEY_LEFTCTRL"
await_stream "$from" "$(printf '%s\n' "$KEY_LEFTCTRL pressed 0" "$KEY_C pressed 4" "$KEY_C released 4" \
  "$KEY_C pressed 4" "$KEY_C released 4" "$KEY_LEFTCTRL released 4" "end 0")" "locked Ctrl"

# A latched modifier covers the next click of any pointer.
from=$(log_mark)
tap "$KEY_LEFTCTRL"
"$POINTER" 1280 720 move 640 360 press "$BTN_LEFT" release "$BTN_LEFT" > /dev/null
await_new "$from" "keyboard-key code=$KEY_LEFTCTRL state=released" "sticky Ctrl and a click"
order=$(tail -n +"$((from + 1))" "$LOG" | grep -E '^(keyboard-key|pointer-button)')
expected=$(printf '%s\n' "keyboard-key code=$KEY_LEFTCTRL state=pressed" "pointer-button code=$BTN_LEFT state=pressed" \
  "pointer-button code=$BTN_LEFT state=released" "keyboard-key code=$KEY_LEFTCTRL state=released")
if [[ $order != "$expected" ]]; then
  echo "sticky Ctrl and a click: $(tr '\n' '|' <<< "$order")"
  exit 1
fi

# Turning a feature off lets go of what it latched, and of nothing the hand still holds.
from=$(log_mark)
tap "$KEY_LEFTCTRL"
key press "$KEY_A"
setting sticky_keys false
key release "$KEY_A"
await_stream "$from" "$(printf '%s\n' "$KEY_LEFTCTRL pressed 0" "$KEY_A pressed 4" "$KEY_A released 4" \
  "$KEY_LEFTCTRL released 4" "end 0")" "latch, hold A, sticky off"
from=$(log_mark)
tap "$KEY_LEFTCTRL"
tap "$KEY_LEFTCTRL"
setting sticky_keys true
tap "$KEY_LEFTCTRL"
setting sticky_keys false
await_stream "$from" "$(printf '%s\n' "$KEY_LEFTCTRL pressed 0" "$KEY_LEFTCTRL released 4" "$KEY_LEFTCTRL pressed 0" \
  "$KEY_LEFTCTRL released 4" "$KEY_LEFTCTRL pressed 0" "$KEY_LEFTCTRL released 4" "end 0")" "sticky off under a latch"

# A key that was down before a feature came on still goes up.
from=$(log_mark)
key press "$KEY_A"
setting bounce_keys true
key release "$KEY_A"
await_stream "$from" "$(printf '%s\n' "$KEY_A pressed 0" "$KEY_A released 0" "end 0")" "bounce on under a held key"

# Bounce keys: the second press is dropped with its release.
setting bounce_keys_delay 1000
from=$(log_mark)
tap "$KEY_B"
tap "$KEY_B"
tap "$KEY_D"
await_stream "$from" "$(printf '%s\n' "$KEY_B pressed 0" "$KEY_B released 0" "$KEY_D pressed 0" "$KEY_D released 0" \
  "end 0")" "bounce"
setting bounce_keys false

# Slow keys: too short reaches nobody; held long enough it arrives.
setting slow_keys_delay 2000
setting slow_keys true
from=$(log_mark)
tap "$KEY_A"
# A virtual keyboard is never filtered.
"$POINTER" 1280 720 keyboard-only tap "$KEY_C" > /dev/null
await_stream "$from" "$(printf '%s\n' "$KEY_C pressed 0" "$KEY_C released 0" "end 0")" "a short slow key"
setting slow_keys_delay 100
from=$(log_mark)
key press "$KEY_B"
await_new "$from" "keyboard-key code=$KEY_B state=pressed" "slow keys"
key release "$KEY_B"
await_stream "$from" "$(printf '%s\n' "$KEY_B pressed 0" "$KEY_B released 0" "end 0")" "a long slow key"
setting slow_keys false

# Mouse keys: keypad 6 moves right, 5 clicks, minus chooses the right button; with Num Lock the keypad types.
setting mouse_keys true
"$POINTER" 1280 720 move 600 360 > /dev/null
"$ANDROMEDA" settle
from=$(log_mark)
key press "$KEY_KP6"
for _ in $(seq 60); do
  (($(tail -n +"$((from + 1))" "$LOG" | grep -c '^pointer-motion') >= 5)) && break
  sleep 0.05
done
key release "$KEY_KP6"
if ! tail -n +"$((from + 1))" "$LOG" | awk -F'[= ]' '
  /^pointer-motion/ { if (n++ == 0) { x = $3; y = $5 } else if ($3 <= last || $5 != y) bad = 1; last = $3 }
  END { exit !(n >= 5 && !bad && last > x) }'; then
  echo "keypad 6 did not move the pointer right: $(tail -n +"$((from + 1))" "$LOG" | tr '\n' '|')"
  exit 1
fi
from=$(log_mark)
tap "$KEY_KP5"
tap "$KEY_KPMINUS"
tap "$KEY_KP5"
await_new "$from" "pointer-button code=$BTN_RIGHT state=released" "mouse keys clicks"
clicks=$(tail -n +"$((from + 1))" "$LOG" | grep -E '^(keyboard-key|pointer-button)')
expected=$(printf 'pointer-button code=%s state=%s\n' "$BTN_LEFT" pressed "$BTN_LEFT" released "$BTN_RIGHT" pressed \
  "$BTN_RIGHT" released)
if [[ $clicks != "$expected" ]]; then
  echo "mouse keys clicks: $(tr '\n' '|' <<< "$clicks")"
  exit 1
fi
from=$(log_mark)
tap "$KEY_NUMLOCK"
tap "$KEY_KP6"
await_new "$from" "keyboard-key code=$KEY_KP6 state=released" "keypad with Num Lock"
tap "$KEY_NUMLOCK"
setting mouse_keys false

await_events "$SHELL_LOG" "accessibility features=0 latched=0 locked=0" 1 "the shell"
echo "sticky, slow, bounce and mouse keys filter a hardware keyboard and leave nothing down"
