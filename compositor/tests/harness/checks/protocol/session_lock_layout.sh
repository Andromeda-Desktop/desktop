#!/usr/bin/env bash
# The lock screen starts on a layout that types Latin letters, or a password goes in as Nepali letters with nothing to
# show for it. Unlocking goes back to the layout from before, with one layout for all windows and with one per window.
# harness: keyboard=none
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"

readonly DESKTOP=${ANDROMEDA_DESKTOP_CLIENT:-./build-debug/tests/desktop-client}
readonly WINDOW_CLIENT=${ANDROMEDA_UNMAP_CLIENT:-./build-debug/tests/unmap-client}
readonly SAVED=$(dirname "$ANDROMEDA_CONFIG")/settings.toml
trap 'rm -f "$SAVED"; "$ANDROMEDA" msg config-reload > /dev/null' EXIT

expect_layout() {
  local got
  got=$("$ANDROMEDA" keyboard-layouts --json | jq -r '.names[.current_index]')
  [[ $got == "$1" ]] && return 0
  echo "$2: the layout is '$got', expected '$1'"
  exit 1
}

# lock_cycle NAME ON_LOCK [CHANGE_TO]: lock, expect ON_LOCK, change the layout there when asked, unlock.
lock_cycle() {
  local log="$ANDROMEDA_RUNTIME_DIR/lock-$1.log" fifo="$ANDROMEDA_RUNTIME_DIR/lock-$1" fd pid
  mkfifo "$fifo"
  exec {fd}<> "$fifo"
  LOG_LOCK_INPUT=1 "$ANDROMEDA_LOCK_CLIENT" <&"$fd" > "$log" 2>&1 &
  pid=$!
  await_events "$log" locked 1 "the lock ($1)"
  await_events "$log" keyboard-enter 1 "the lock screen's keyboard focus ($1)"
  expect_layout "$2" "$1, on the lock screen"
  if [[ -n ${3:-} ]]; then
    "$ANDROMEDA" msg "keyboard-layout-set:$3" > /dev/null
    expect_layout "$3" "$1, changed on the lock screen"
  fi
  echo unlock >&"$fd"
  wait "$pid"
  exec {fd}>&-
}

# A real keyboard joins the seat with its first key; virtual ones have a keymap of their own.
"$ANDROMEDA" seat-key-test tap 29 > /dev/null
"$WINDOW_CLIENT" lock-layout-window > "$ANDROMEDA_RUNTIME_DIR/window.log" 2>&1 &
for _ in $(seq 60); do
  [[ $("$ANDROMEDA" windows --json | jq '[.[] | select(.active)] | length') == 1 ]] && break
  sleep 0.05
done

# The shell's password prompts take their layout from password_index.
expect_password_layout() {
  local got
  got=$("$ANDROMEDA" keyboard-layouts --json | jq -r '.names[.password_index]')
  [[ $got == "$1" ]] && return 0
  echo "$2: the password layout is '$got', expected '$1'"
  exit 1
}

"$DESKTOP" settings-set input.keyboard.layout us,np
"$ANDROMEDA" msg "keyboard-layout-set:Nepali" > /dev/null
expect_password_layout "English (US)" "with Nepali in use"
lock_cycle nepali "English (US)"
expect_layout Nepali "after the unlock"
lock_cycle changed "English (US)" Nepali
expect_layout Nepali "after a change on the lock screen"
"$ANDROMEDA" msg "keyboard-layout-set:English (US)" > /dev/null
lock_cycle english "English (US)"
expect_layout "English (US)" "after a lock that changed nothing"

"$DESKTOP" settings-set input.keyboard.layout np,us
"$DESKTOP" settings-set input.keyboard.track_layout window
"$ANDROMEDA" msg "keyboard-layout-set:Nepali" > /dev/null
lock_cycle window-nepali "English (US)"
expect_layout Nepali "after the unlock, one layout per window"
"$ANDROMEDA" msg "keyboard-layout-set:English (US)" > /dev/null
lock_cycle window-english "English (US)"
expect_layout "English (US)" "after the unlock, one layout per window, English"

"$DESKTOP" settings-set input.keyboard.track_layout global
"$DESKTOP" settings-set input.keyboard.layout np
expect_password_layout Nepali "with Nepali alone"
lock_cycle only-nepali Nepali
expect_layout Nepali "after the unlock, Nepali alone"
echo "the lock screen types Latin letters and the unlock brings the layout back"
