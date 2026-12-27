#!/usr/bin/env bash
# A stopped app with three windows misses a ping and all are "not responding". Once it runs again it answers, and the
# marks go, although no window has anything to draw. The ping timeout is 4 s.
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"

TRANSIENT_SUITE=1 "$ANDROMEDA_UNMAP_CLIENT" dialog 300 200 > "$ANDROMEDA_RUNTIME_DIR/app.log" 2>&1 &
app=$!
"$ANDROMEDA_UNMAP_CLIENT" healthy 300 200 > "$ANDROMEDA_RUNTIME_DIR/healthy.log" 2>&1 &
await_count 4
"$ANDROMEDA" settle
marked() { "$ANDROMEDA" windows --json | jq '[.[] | select(.not_responding)] | length'; }
marked_is() { [[ $(marked) == "$1" ]]; }
marked_is 0 || { echo "a window is marked before anything hung"; exit 1; }

"$ANDROMEDA" msg "window-focus:$("$ANDROMEDA" windows --json | jq -r '.[] | select(.title == "dialog") | .id')" > /dev/null
await_active dialog
trap 'kill -CONT "$app" 2> /dev/null || true' EXIT
kill -STOP "$app"
"$ANDROMEDA_POINTER_CLIENT" 1280 720 keyboard-only tap 30
await_until 100 0.1 marked_is 3 || { echo "the stopped app has $(marked) marked windows, want 3"; exit 1; }
kill -CONT "$app"
await_until 40 0.05 marked_is 0 || { echo "$(marked) windows are still marked after the app answered"; exit 1; }
echo "an app that answers again clears the mark of all its windows"
