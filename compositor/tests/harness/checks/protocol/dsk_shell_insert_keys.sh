#!/usr/bin/env bash
# dsk_shell_v1 insert_text with no text input types the text as key presses: characters of the layout on their own
# keys, every other one too, with held and locked modifiers kept out of the text and back afterwards.
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"

readonly OBSERVER="${ANDROMEDA_SEAT_LOG_CLIENT:-./build-debug/tests/seat-log-client}"
readonly SHELL_CLIENT="${ANDROMEDA_DESKTOP_CLIENT:-./build-debug/tests/desktop-client}"
readonly SHELL_LOG="$ANDROMEDA_RUNTIME_DIR/shell-events.log"
readonly WINDOW_LOG="$ANDROMEDA_RUNTIME_DIR/window.log"
readonly SHELL_FIFO="$ANDROMEDA_RUNTIME_DIR/shell-control"
readonly KEY_A=30 KEY_B=48 KEY_ENTER=28 KEY_LEFTCTRL=29 KEY_CAPSLOCK=58

shell() { echo "$1" >&"$shell_fd"; }
# What the window read, Return shown as ^M.
typed() { sed -n "s/^typed '\(.*\)'$/\1/p" "$WINDOW_LOG" | tr -d '\n' | sed 's/\r/^M/g'; }
await_typed() {
  for _ in $(seq 100); do
    [[ $(typed) == "$1" ]] && return 0
    sleep 0.05
  done
  echo "$2: the window read '$(typed)', expected '$1'"
  exit 1
}

mkfifo "$SHELL_FIFO"
exec {shell_fd}<> "$SHELL_FIFO"
LOG_TYPED_TEXT=1 "$OBSERVER" key-window > "$WINDOW_LOG" 2>&1 &
await_events "$WINDOW_LOG" keyboard-enter 1 "the window's keyboard focus"
"$SHELL_CLIENT" shell-events <&"$shell_fd" > "$SHELL_LOG" 2>&1 &
await_events "$SHELL_LOG" ready 1 "the shell stand-in"

printf 'insert ab\\n\n' >&"$shell_fd"
await_events "$WINDOW_LOG" "keyboard-key code=$KEY_ENTER state=released" 1 "the newline's release"
expected=$(printf 'keyboard-key code=%s state=%s\n' \
  "$KEY_A" pressed "$KEY_A" released "$KEY_B" pressed "$KEY_B" released "$KEY_ENTER" pressed "$KEY_ENTER" released)
actual=$(grep '^keyboard-key' "$WINDOW_LOG")
if [[ $actual != "$expected" ]]; then
  echo "the window saw other keys than a, b and Return: $(tr '\n' '|' <<< "$actual")"
  exit 1
fi
await_typed "ab^M" "a text the layout holds"

"$ANDROMEDA" seat-key-test tap "$KEY_CAPSLOCK" > /dev/null
"$ANDROMEDA" seat-key-test press "$KEY_LEFTCTRL" > /dev/null
shell "insert Hi There! 1+1=2"
await_typed "ab^MHi There! 1+1=2" "Shift where a level needs it, Ctrl held and Caps Lock on"
shell "insert Héllo Привет 漢 😀"
await_typed "ab^MHi There! 1+1=2Héllo Привет 漢 😀" "characters the layout lacks"

# The layout is back, and Caps Lock is still on.
"$ANDROMEDA" seat-key-test release "$KEY_LEFTCTRL" > /dev/null
"$ANDROMEDA" seat-key-test tap "$KEY_A" > /dev/null
await_typed "ab^MHi There! 1+1=2Héllo Привет 漢 😀A" "a key pressed after the typed texts"
"$ANDROMEDA" seat-key-test tap "$KEY_CAPSLOCK" > /dev/null
echo "insert_text typed every character, without the held and locked modifiers, and left the keyboard as it was"
