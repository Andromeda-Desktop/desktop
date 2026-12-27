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
trap 'rm -f "$SAVED"; "$ANDROMEDA" msg config-reload > /dev/null' EXIT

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

"$DESKTOP" settings-set input.keyboard.layout us,np
super_space
expect_layout "Nepali" "the first Super+Space"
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
super_space
echo unlock >&"$lock_fd"
wait "$lock_pid"
# The one after the unlock is the first the shell hears of: neither a switch nor the lock screen asked.
super_space
expect_launcher_asks 1 "Super+Space with one layout"
