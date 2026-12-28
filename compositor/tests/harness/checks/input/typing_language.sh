#!/usr/bin/env bash
# input.typing_language: with two layouts Super+Space moves to the next one, also on the lock screen, and asks for no
# launcher; with one it asks the shell for the launcher, but not on the lock screen. keyboard-layout-set picks by name.
# harness: keyboard=none
set -euo pipefail

source "$ANDROMEDA_HARNESS_LIB"

readonly KEY_SPACE=57 KEY_LEFTMETA=125
readonly DESKTOP=${ANDROMEDA_DESKTOP_CLIENT:-./build-debug/tests/desktop-client}
readonly SAVED=$(dirname "$ANDROMEDA_CONFIG")/settings.toml
readonly SHELL_LOG="$ANDROMEDA_RUNTIME_DIR/typing-language-shell.log"
readonly SHELL_FIFO="$ANDROMEDA_RUNTIME_DIR/typing-language-shell-control"
readonly LOCK_LOG="$ANDROMEDA_RUNTIME_DIR/typing-language-lock.log"
readonly LOCK_FIFO="$ANDROMEDA_RUNTIME_DIR/typing-language-lock-control"
readonly LAYOUT_LOG="$ANDROMEDA_RUNTIME_DIR/typing-language-events.log"
layout_sub_pid=
trap 'if [[ -n "$layout_sub_pid" ]]; then kill "$layout_sub_pid" 2>/dev/null || true; wait "$layout_sub_pid" 2>/dev/null || true; fi; rm -f "$SAVED"; "$ANDROMEDA" msg config-reload > /dev/null' EXIT

expect_layout_event() {
  local predicate=$1
  for _ in $(seq 40); do
    jq -e -s "any(.[]; .event == \"keyboard_layout\" and (.data | $predicate))" "$LAYOUT_LOG" >/dev/null 2>&1 && return 0
    sleep 0.05
  done
  echo "missing keyboard layout event: $predicate"
  cat "$LAYOUT_LOG"
  exit 1
}

super_space() {
  "$ANDROMEDA" seat-key-test press "$KEY_LEFTMETA" > /dev/null
  "$ANDROMEDA" seat-key-test tap "$KEY_SPACE" > /dev/null
  "$ANDROMEDA" seat-key-test release "$KEY_LEFTMETA" > /dev/null
}
active_layout() { "$ANDROMEDA" keyboard-layouts --json | jq -r '.names[.current_index]'; }
expect_layout() {
  local got
  got=$(active_layout)
  if [[ $got != "$1" ]]; then
    echo "$2: the layout is '$got', expected '$1'"
    exit 1
  fi
}
launcher_asks() { grep -c 'action.*panel-toggle launcher' "$SHELL_LOG" || true; }
expect_launcher_asks() {
  for _ in $(seq 40); do
    [[ $(launcher_asks) == "$1" ]] && return 0
    sleep 0.05
  done
  echo "$2: the shell was asked for the launcher $(launcher_asks) times, expected $1"
  exit 1
}

cat >> "$ANDROMEDA_CONFIG" <<EOF

[keybinds]
"Mod+Space" = { action = "keyboard-layout-next-or-launcher", repeat = false, allow_when_locked = true }
EOF
"$ANDROMEDA" msg config-reload > /dev/null
mkfifo "$SHELL_FIFO"
exec {shell_fd}<> "$SHELL_FIFO"
"$DESKTOP" shell-events <&"$shell_fd" > "$SHELL_LOG" 2>&1 &
await_events "$SHELL_LOG" ready 1 "the shell stand-in"

"$ANDROMEDA" subscribe keyboard_layout > "$LAYOUT_LOG" &
layout_sub_pid=$!
expect_layout_event '.available == false and .names == [] and .current_index == -1'

"$DESKTOP" settings-set input.keyboard.layout us,np
super_space
expect_layout "Nepali" "the first Super+Space"
expect_layout_event '.available == true and .names[.current_index] == "Nepali"'
super_space
expect_layout "English (US)" "the second Super+Space"

"$ANDROMEDA" msg "keyboard-layout-set:Nepali" > /dev/null
expect_layout "Nepali" "keyboard-layout-set"
if "$ANDROMEDA" msg "keyboard-layout-set:Klingon" > /dev/null 2>&1; then
  echo "keyboard-layout-set took a layout no keyboard has"
  exit 1
fi
expect_layout "Nepali" "an unknown layout"

mkfifo "$LOCK_FIFO"
exec {lock_fd}<> "$LOCK_FIFO"
"$ANDROMEDA_LOCK_CLIENT" <&"$lock_fd" > "$LOCK_LOG" 2>&1 &
lock_pid=$!
await_events "$LOCK_LOG" locked 1 "the lock"
expect_layout "English (US)" "the lock screen"
super_space
expect_layout "Nepali" "Super+Space on the lock screen"

"$DESKTOP" settings-set input.keyboard.layout us
expect_layout_event '.available == true and .names == ["English (US)"] and .current_index == 0'
super_space
echo unlock >&"$lock_fd"
wait "$lock_pid"
# The one after the unlock is the first the shell hears of: neither a switch nor the lock screen asked.
super_space
expect_launcher_asks 1 "Super+Space with one layout"
