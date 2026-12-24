#!/usr/bin/env bash
# Sticky keys: the second lone tap of a modifier with a tap bind runs it and frees the modifier; where the bind may
# not run (no bind, another modifier in between, an inhibitor, the lock screen) the second tap locks as before.
# harness: keyboard=none
set -euo pipefail

source "$ANDROMEDA_HARNESS_LIB"

readonly KEY_T=20 KEY_LEFTSHIFT=42 KEY_LEFTCTRL=29 KEY_LEFTMETA=125
readonly OBSERVER="${ANDROMEDA_SEAT_LOG_CLIENT:-./build-debug/tests/seat-log-client}"
readonly DESKTOP=${ANDROMEDA_DESKTOP_CLIENT:-./build-debug/tests/desktop-client}
readonly SAVED=$(dirname "$ANDROMEDA_CONFIG")/settings.toml
readonly LOG="$ANDROMEDA_RUNTIME_DIR/super-tap-window.log"
readonly SHELL_LOG="$ANDROMEDA_RUNTIME_DIR/super-tap-shell.log"
readonly SHELL_FIFO="$ANDROMEDA_RUNTIME_DIR/super-tap-shell-control"
readonly LOCK_LOG="$ANDROMEDA_RUNTIME_DIR/super-tap-lock.log"
readonly LOCK_FIFO="$ANDROMEDA_RUNTIME_DIR/super-tap-lock-control"
readonly MARK="$ANDROMEDA_RUNTIME_DIR/super-tap-binds"
trap 'rm -f "$SAVED"; "$ANDROMEDA" msg config-reload > /dev/null' EXIT

tap() { "$ANDROMEDA" seat-key-test tap "$1" > /dev/null; }

# The shell's last state: latched and locked masks (Shift 1, Control 2, Super 16).
await_sticking() {
  local expected="accessibility features=1 latched=$1 locked=$2" got
  for _ in $(seq 60); do
    got=$(grep '^accessibility features=' "$SHELL_LOG" | tail -n 1)
    [[ $got == "$expected" ]] && return 0
    sleep 0.05
  done
  echo "$3: the shell last heard '$got', expected '$expected'"
  exit 1
}
double_tap_locks() {
  tap "$KEY_LEFTMETA"
  await_sticking 16 0 "$1, first tap"
  tap "$KEY_LEFTMETA"
  await_sticking 0 16 "$1, second tap"
  tap "$KEY_LEFTMETA"
  await_sticking 0 0 "$1, third tap"
}
double_tap_runs() {
  tap "$KEY_LEFTMETA"
  await_sticking 16 0 "$1, first tap"
  tap "$KEY_LEFTMETA"
  await_log_count "$MARK" tap "$2"
  await_sticking 0 0 "$1, second tap"
}

# Each key event of the window after line $1 as "code state".
stream() {
  awk -v from="$1" 'NR > from && /^keyboard-key/ { split($2, c, "="); split($3, s, "="); print c[2], s[2] }' "$LOG"
}

: > "$MARK"
cat >> "$ANDROMEDA_CONFIG" <<EOF

[keybinds]
"Super" = "spawn:echo tap >> $MARK"
"Mod+T" = "spawn:echo chord >> $MARK"
EOF
"$ANDROMEDA" msg config-reload > /dev/null

"$OBSERVER" super-tap-window > "$LOG" 2>&1 &
await_active super-tap-window
mkfifo "$SHELL_FIFO"
exec {shell_fd}<> "$SHELL_FIFO"
DESKTOP_CLIENT_SHELL_VERSION=14 "$DESKTOP" shell-events <&"$shell_fd" > "$SHELL_LOG" 2>&1 &
await_events "$SHELL_LOG" ready 1 "the shell stand-in"
"$DESKTOP" settings-set input.accessibility.sticky_keys true
await_sticking 0 0 "sticky keys on"

from=$(wc -l < "$LOG")
double_tap_runs "Super" 1
expected=$(printf '%s\n' "$KEY_LEFTMETA pressed" "$KEY_LEFTMETA released")
for _ in $(seq 60); do
  [[ $(stream "$from") == "$expected" ]] && break
  sleep 0.05
done
if [[ $(stream "$from") != "$expected" ]]; then
  echo "two Super taps: the window saw $(stream "$from" | tr '\n' '|')"
  exit 1
fi

# One tap and a key: the chord runs, not the tap bind.
tap "$KEY_LEFTMETA"
await_sticking 16 0 "before Super+T"
tap "$KEY_T"
await_log_count "$MARK" chord 1
await_sticking 0 0 "after Super+T"

# A modifier without a tap bind locks.
tap "$KEY_LEFTCTRL"
tap "$KEY_LEFTCTRL"
await_sticking 0 2 "two Ctrl taps"
tap "$KEY_LEFTCTRL"
await_sticking 0 0 "a third Ctrl tap"

# Another key between the two taps, also one that leaves nothing latched.
tap "$KEY_LEFTMETA"
for _ in 1 2 3; do tap "$KEY_LEFTSHIFT"; done
await_sticking 16 0 "Shift between"
tap "$KEY_LEFTMETA"
await_sticking 0 16 "a second tap after Shift"
tap "$KEY_LEFTMETA"
await_sticking 0 0 "a third tap after Shift"

INHIBIT_SHORTCUTS=1 "$OBSERVER" super-tap-inhibitor > "$ANDROMEDA_RUNTIME_DIR/super-tap-inhibitor.log" 2>&1 &
inhibitor=$!
await_events "$ANDROMEDA_RUNTIME_DIR/super-tap-inhibitor.log" "shortcuts-inhibitor active" 1 "the inhibitor"
double_tap_locks "under a shortcuts inhibitor"
kill "$inhibitor"
wait "$inhibitor" 2> /dev/null || true
await_active super-tap-window

mkfifo "$LOCK_FIFO"
exec {lock_fd}<> "$LOCK_FIFO"
"$ANDROMEDA_LOCK_CLIENT" <&"$lock_fd" > "$LOCK_LOG" 2>&1 &
lock_pid=$!
await_events "$LOCK_LOG" locked 1 "the lock"
double_tap_locks "on the lock screen"
echo unlock >&"$lock_fd"
wait "$lock_pid"
await_active super-tap-window

double_tap_runs "Super after all of that" 2
if [[ $(sort "$MARK" | uniq -c | tr -s ' ' | tr '\n' ';') != " 1 chord; 2 tap;" ]]; then
  echo "the binds ran: $(tr '\n' '|' < "$MARK")"
  exit 1
fi
