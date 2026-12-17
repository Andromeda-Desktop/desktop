#!/usr/bin/env bash
# Toggling a tiled column's maximize sends the new state and size in one configure: a state-only configure first
# would make the client lay out and draw a frame at the old size, then again at the new one. Restoring shrinks the
# column under a cropped motion, so its client keeps the larger size with the new state until the motion ends, then
# gets the column size: it never draws smaller than the box it is shown in.
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"

readonly LOG="$ANDROMEDA_RUNTIME_DIR/maximize-one-configure.log"

# Toggles with `action` and expects `want` configures, the last at the column size when restoring.
expect_configures() {
  local log=$1 step=$2 want=$3
  shift 3
  local before
  before=$(events "$log" configured-size=)
  "$@"
  await_events "$log" configured-size= $((before + want))
  "$ANDROMEDA" settle > /dev/null
  local sent sizes
  sent=$(($(events "$log" configured-size=) - before))
  sizes=$(grep configured-size= "$log" | tail -n "$sent" | tr '\n' ' ')
  ((sent == want)) || { echo "$step sent $sent configures, want $want: $sizes"; exit 1; }
  if ((want == 2)) && [[ $sizes != *"configured-size=1264x704 configured-size=640x704 "* ]]; then
    echo "$step did not keep the maximized size until the column size: $sizes"
    exit 1
  fi
}

LOG_CONFIGURES=1 FOLLOW_CONFIGURES=1 "$ANDROMEDA_UNMAP_CLIENT" maximize-one-configure 640 480 > "$LOG" 2>&1 &
await_events "$LOG" mapped 1
"$ANDROMEDA" settle > /dev/null

expect_configures "$LOG" maximize 1 "$ANDROMEDA" msg window-toggle-maximize
expect_configures "$LOG" restore 2 "$ANDROMEDA" msg window-toggle-maximize

# A maximize the client asks for gets the same configures.
readonly CLIENT_LOG="$ANDROMEDA_RUNTIME_DIR/maximize-one-configure-client.log"
readonly CONTROL_FIFO="$ANDROMEDA_RUNTIME_DIR/maximize-one-configure-control"
mkfifo "$CONTROL_FIFO"
exec {control_fd}<>"$CONTROL_FIFO"
MAXIMIZE_ON_STDIN=1 LOG_CONFIGURES=1 FOLLOW_CONFIGURES=1 "$ANDROMEDA_UNMAP_CLIENT" maximize-one-configure-client 640 480 \
  < "$CONTROL_FIFO" > "$CLIENT_LOG" 2>&1 &
await_events "$CLIENT_LOG" mapped 1
"$ANDROMEDA" settle > /dev/null

request() { echo "$1" >&"$control_fd"; }
expect_configures "$CLIENT_LOG" "client request m" 1 request m
expect_configures "$CLIENT_LOG" "client request M" 2 request M
