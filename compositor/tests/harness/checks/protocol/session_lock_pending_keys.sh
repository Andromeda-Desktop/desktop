#!/usr/bin/env bash
# harness: outputs=1
# harness: lock-surface-ms=3000
# Keys typed between a lock request and the first lock frame reach neither the focused window nor the lock. Before the
# request the window gets them (the control); once locked, the lock surface does.
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"

readonly OBSERVER="${ANDROMEDA_SEAT_LOG_CLIENT:-./build-debug/tests/seat-log-client}"
readonly LOCK_CLIENT="${ANDROMEDA_LOCK_CLIENT:-./build-debug/tests/lock-client}"
readonly WINDOW_LOG="$ANDROMEDA_RUNTIME_DIR/window.log"
readonly LOCK_LOG="$ANDROMEDA_RUNTIME_DIR/lock-client.log"
readonly LOCK_FIFO="$ANDROMEDA_RUNTIME_DIR/lock-control"
readonly KEY_A=30
readonly KEY_S=31
readonly KEY_D=32

tap() { "$ANDROMEDA_POINTER_CLIENT" 1280 720 keyboard-only tap "$1" > /dev/null; }

mkfifo "$LOCK_FIFO"
exec {lock_fd}<> "$LOCK_FIFO"
"$OBSERVER" key-window > "$WINDOW_LOG" 2>&1 &
await_events "$WINDOW_LOG" keyboard-enter 1 "the window's keyboard focus"
tap "$KEY_A"
await_events "$WINDOW_LOG" "keyboard-key code=$KEY_A state=pressed" 1 "the control: a key before the lock request"

LOG_LOCK_INPUT=1 "$LOCK_CLIENT" --defer-commit <&"$lock_fd" > "$LOCK_LOG" 2>&1 &
await_events "$LOCK_LOG" configured 1 "the lock request"
tap "$KEY_S"
if [[ $(events "$LOCK_LOG" locked) != 0 ]]; then
  echo "the session locked before the key was typed; the check saw nothing"
  exit 1
fi

echo commit >&"$lock_fd"
await_events "$LOCK_LOG" locked 1 "the lock"
await_events "$LOCK_LOG" keyboard-enter 1 "the lock surface's keyboard focus"
tap "$KEY_D"
await_events "$LOCK_LOG" "keyboard-key code=$KEY_D state=pressed" 1 "a key on the lock surface"
if [[ $(events "$WINDOW_LOG" "keyboard-key code=$KEY_S") != 0 || $(events "$LOCK_LOG" "keyboard-key code=$KEY_S") != 0 ]]; then
  echo "a key typed while the lock was pending arrived: window=$(tr '\n' '|' < "$WINDOW_LOG") lock=$(tr '\n' '|' < "$LOCK_LOG")"
  exit 1
fi

echo unlock >&"$lock_fd"
await_events "$LOCK_LOG" unlocked 1 "the unlock"
await_events "$WINDOW_LOG" keyboard-enter 2 "the window's focus after the unlock"
tap "$KEY_A"
await_events "$WINDOW_LOG" "keyboard-key code=$KEY_A state=pressed" 2 "a key after the unlock"
echo "keys typed while the lock was pending reached nobody; the lock surface and the unlocked window got theirs"
