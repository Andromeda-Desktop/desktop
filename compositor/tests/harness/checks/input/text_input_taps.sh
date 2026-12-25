#!/usr/bin/env bash
# dsk_shell_v1 set_text_input_taps: a click in a text field is reported only while the shell asks for the pointer, and
# only then are fields followed on a computer without a touch screen; a drag is no click, the set ends with the shell
# that sent it, and an unknown kind is a protocol error.
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"

readonly OBSERVER="${ANDROMEDA_SEAT_LOG_CLIENT:-./build-debug/tests/seat-log-client}"
readonly DESKTOP="${ANDROMEDA_DESKTOP_CLIENT:-./build-debug/tests/desktop-client}"
readonly SHELL_LOG="$ANDROMEDA_RUNTIME_DIR/taps-shell.log"
readonly SHELL_FIFO="$ANDROMEDA_RUNTIME_DIR/taps-shell-requests"
readonly WINDOW_LOG="$ANDROMEDA_RUNTIME_DIR/taps-window.log"
readonly TAPPED='text-input-tapped'

mkfifo "$SHELL_FIFO"
exec {requests}<> "$SHELL_FIFO"
DESKTOP_CLIENT_SHELL_VERSION=17 "$DESKTOP" shell-events <&"$requests" > "$SHELL_LOG" 2>&1 &
shell_pid=$!
await_events "$SHELL_LOG" ready 1 "the shell stand-in"

ENABLE_TEXT_INPUT=1 TEXT_INPUT_CURSOR_RECT=40,60,2,18 TEXT_INPUT_COMMIT_ON_CLICK=1 LOG_POINTER_INPUT=1 \
  "$OBSERVER" taps-window > "$WINDOW_LOG" 2>&1 &
await_active taps-window
"$ANDROMEDA" settle > /dev/null
read -r x y < <("$ANDROMEDA" windows --json | jq -r '.[0] | "\(.x) \(.y)"')
caret_x=$((x + 41)) caret_y=$((y + 69))

marks=0
synced() {
  marks=$((marks + 1))
  echo "mark $marks" >&"$requests"
  await_lines "$SHELL_LOG" "mark $marks\$" 1
}
releases=0
# The client has the release, and the compositor the commit that answers it.
released() {
  releases=$((releases + 1))
  await_lines "$WINDOW_LOG" 'pointer-button code=272 state=released' "$releases"
  "$ANDROMEDA" settle > /dev/null
  synced
}
click() {
  "$ANDROMEDA_POINTER_CLIENT" 1280 720 move "$caret_x" "$caret_y" click 272 > /dev/null
  released
}
unfollowed() {
  if grep -q '^text-input-enter' "$WINDOW_LOG"; then
    echo "$1: the field is followed"
    exit 1
  fi
}
tapped() {
  local got
  got=$(events "$SHELL_LOG" "$TAPPED")
  if ((got != $1)); then
    echo "$2: $got taps reported, expected $1"
    exit 1
  fi
}

click
unfollowed "by default"
tapped 0 "a click by default"

echo "text-input-taps 2" >&"$requests"
synced
click
unfollowed "with the pen asked for and none used"
tapped 0 "a click with only the pen asked for"

echo "text-input-taps 4" >&"$requests"
await_events "$WINDOW_LOG" text-input-enter 1 "the field with the pointer asked for"
click
await_events "$SHELL_LOG" "$TAPPED" 1 "a click with the pointer asked for"

"$ANDROMEDA_POINTER_CLIENT" 1280 720 move "$caret_x" "$caret_y" press 272 move $((caret_x + 200)) "$caret_y" \
  release 272 > /dev/null
released
tapped 1 "a drag"

echo "text-input-taps 1" >&"$requests"
await_events "$WINDOW_LOG" text-input-leave 1 "the field once only fingers count"
click
tapped 1 "a click with only fingers asked for"

echo "text-input-taps 4" >&"$requests"
await_events "$WINDOW_LOG" text-input-enter 2 "the field with the pointer asked for again"
click
await_events "$SHELL_LOG" "$TAPPED" 2 "a second click"
tapped 2 "after the second click"

kill "$shell_pid"
wait "$shell_pid" || true
await_events "$WINDOW_LOG" text-input-leave 2 "the field once the shell is gone"

readonly ERROR_LOG="$ANDROMEDA_RUNTIME_DIR/taps-error.log"
echo "text-input-taps 8" | DESKTOP_CLIENT_SHELL_VERSION=17 timeout 10 "$DESKTOP" shell-events > "$ERROR_LOG" 2>&1 || true
if ! grep -q 'error 2: unknown text_input_tap bits 8' "$ERROR_LOG"; then
  echo "an unknown tap kind raised no protocol error: $(tr '\n' '|' < "$ERROR_LOG")"
  exit 1
fi
echo "a click opens the keyboard only when the shell asks for the pointer"
