#!/usr/bin/env bash
# harness: outputs=2
# What ends a dsk_still_v1: no overlay for 2 s, a killed client, a removed or rescaled screen, a lock. A second still is
# refused while one holds, stills follow each other, and only a layer surface can be named as an overlay.
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"
fail() { echo "$1"; exit 1; }

readonly DIR="$ANDROMEDA_RUNTIME_DIR/still-ends"
mkdir -p "$DIR"
pids=()
trap 'kill "${pids[@]}" 2> /dev/null || true' EXIT

# Starts a still client, its commands on fd $control and its events in $LOG.
client() {
  LOG="$DIR/$1.log"
  mkfifo "$DIR/$1.fifo"
  exec {control}<> "$DIR/$1.fifo"
  "$ANDROMEDA_STILL_CLIENT" <&"$control" > "$LOG" 2>&1 &
  client_pid=$!
  pids+=("$client_pid")
  await_lines "$LOG" 'ready' 1
}
say() { printf '%s\n' "$*" >&"$control"; }
frames() {
  local before
  before=$(grep -c '^frames ' "$LOG" || true)
  say frames
  await_lines "$LOG" 'frames ' $((before + 1)) > /dev/null
  grep '^frames ' "$LOG" | tail -1 | awk '{ print $2 }'
}
drew_at_least() { (($(frames) >= $1)); }

# A held still refuses a second one, and ends only for want of an overlay.
client first
say "animate HEADLESS-1"
await_lines "$LOG" 'animating' 1
say "still quiet"
say "overlay HEADLESS-1"
await_lines "$LOG" 'still 1 done' 1
say "still quiet"
await_lines "$LOG" 'still 2 failed 5' 1
say destroy
await_lines "$LOG" 'released' 1
# 150 client frames are more than the 2 s an overlay may be missing for.
drew=$(frames)
await_until 400 0.025 drew_at_least $((drew + 150)) || fail "the client below stopped drawing on a held screen"
grep -q '^still 1 failed' "$LOG" && fail "a still with an overlay ended: $(grep '^still 1 failed' "$LOG")"
say unoverlay
await_lines "$LOG" 'still 1 failed 6' 1
say destroy
await_lines "$LOG" 'released' 2

# Two in a row, the second without any overlay.
say "still quiet"
await_lines "$LOG" 'still 3 done' 1
say destroy
await_lines "$LOG" 'released' 3
say "still quiet"
await_lines "$LOG" 'still 4 done' 1
await_lines "$LOG" 'still 4 failed 6' 1
say destroy
await_lines "$LOG" 'released' 4

# A killed client leaves nothing held.
client killed
killed_control=$control
say "still quiet"
say "overlay HEADLESS-1 FFFF0000 64 64"
await_lines "$LOG" 'still 1 done' 1
kill -KILL "$client_pid"
wait "$client_pid" 2> /dev/null || true
exec {killed_control}>&-
client after
say "still quiet"
await_lines "$LOG" 'still 1 done' 1
say destroy
await_lines "$LOG" 'released' 1

# A scale change, then a removed screen.
say "still quiet"
say "overlay HEADLESS-1"
await_lines "$LOG" 'still 2 done' 1
printf '\n[output.HEADLESS-2]\nscale = 1.25\n' >> "$ANDROMEDA_CONFIG"
"$ANDROMEDA" msg config-reload > /dev/null
await_lines "$LOG" 'still 2 failed 3' 1
say destroy
await_lines "$LOG" 'released' 2
say "still quiet"
say "overlay HEADLESS-1"
# On the screen that goes, visible: it is lifted over the held picture then.
say "overlay HEADLESS-2 FFFF0000 64 64"
await_lines "$LOG" 'overlay-mapped HEADLESS-2' 1
await_lines "$LOG" 'still 3 done' 1
"$ANDROMEDA" output-destroy HEADLESS-2 > /dev/null
await_lines "$LOG" 'still 3 failed 2' 1
await_lines "$LOG" 'layer-closed' 1
say destroy
await_lines "$LOG" 'released' 3

# A lock ends the still before the lock surface shows, and none starts while locked.
say "still quiet"
say "overlay HEADLESS-1"
await_lines "$LOG" 'still 4 done' 1
mkfifo "$DIR/lock.fifo"
exec {lock}<> "$DIR/lock.fifo"
"$ANDROMEDA_LOCK_CLIENT" <&"$lock" > "$DIR/lock.log" 2>&1 &
lock_pid=$!
pids+=("$lock_pid")
await_lines "$DIR/lock.log" locked 1
await_lines "$LOG" 'still 4 failed 0' 1
say destroy
await_lines "$LOG" 'released' 4
say "still quiet"
await_lines "$LOG" 'still 5 failed 0' 1
grep -q '^still 5 frame' "$LOG" && fail "a still of a locked session sent a frame"
printf 'unlock\n' >&"$lock"
wait "$lock_pid"

# Only a layer surface is an overlay.
client bad
say "still quiet"
say bad-overlay
await_lines "$LOG" 'error protocol dsk_still_v1 0' 1
echo "busy, no overlay, killed client, scale change, removed screen and lock each end a still"
