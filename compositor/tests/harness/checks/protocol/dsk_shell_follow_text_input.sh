#!/usr/bin/env bash
# Without an input method or a touch screen, dsk_shell_v1 reports text fields only while a shell asks for it with
# follow_text_input, as it does while its on-screen keyboard is open. The report ends when the shell stops asking.
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"

readonly OBSERVER="${ANDROMEDA_SEAT_LOG_CLIENT:-./build-debug/tests/seat-log-client}"
readonly SHELL_CLIENT="${ANDROMEDA_DESKTOP_CLIENT:-./build-debug/tests/desktop-client}"
readonly SHELL_LOG="$ANDROMEDA_RUNTIME_DIR/shell-events.log"
readonly SHELL_REQUESTS="$ANDROMEDA_RUNTIME_DIR/shell-requests.fifo"
readonly WINDOW_LOG="$ANDROMEDA_RUNTIME_DIR/window.log"
readonly ENABLED='text-input-state enabled=1'
readonly DISABLED='text-input-state enabled=0'

mkfifo "$SHELL_REQUESTS"
DESKTOP_CLIENT_SHELL_VERSION=14 "$SHELL_CLIENT" shell-events < "$SHELL_REQUESTS" > "$SHELL_LOG" 2>&1 &
exec {requests}> "$SHELL_REQUESTS"
await_events "$SHELL_LOG" ready 1 "the shell stand-in"

ENABLE_TEXT_INPUT=1 "$OBSERVER" text-window > "$WINDOW_LOG" 2>&1 &
await_count 1
echo "mark unfollowed" >&"$requests"
await_events "$SHELL_LOG" "mark unfollowed" 1 "the shell stand-in"
if grep -q "^$ENABLED" "$SHELL_LOG"; then
  echo "a text field was reported though no shell follows text input"
  exit 1
fi

echo "follow-text-input 1" >&"$requests"
await_events "$SHELL_LOG" "$ENABLED" 1 "the report of the field that has the focus"
disabled=$(events "$SHELL_LOG" "$DISABLED")
echo "follow-text-input 0" >&"$requests"
await_events "$SHELL_LOG" "$DISABLED" $((disabled + 1)) "the end of the report"

echo "follow-text-input 1" >&"$requests"
await_events "$SHELL_LOG" "$ENABLED" 2 "the second report"
echo "text fields are reported while a shell follows them"
