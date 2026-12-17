#!/usr/bin/env bash
# The resume check also names a lock surface whose frame callback stays unanswered on a presenting output: such a lock
# client never draws again, so the screen shows a frozen lock. A healthy lock stays quiet.
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"
AWAIT_TRIES=400 AWAIT_STEP=0.025

readonly LOCK_CLIENT="${ANDROMEDA_LOCK_CLIENT:-./build-debug/tests/lock-client}"
readonly LOCK_LOG="$ANDROMEDA_RUNTIME_DIR/lock-frame-client.log"
readonly LOCK_FIFO="$ANDROMEDA_RUNTIME_DIR/lock-frame-control"

mkfifo "$LOCK_FIFO"
exec {lock_fd}<> "$LOCK_FIFO"
"$LOCK_CLIENT" --defer-commit <&"$lock_fd" > "$LOCK_LOG" 2>&1 &
await_events "$LOCK_LOG" configured 1 "the lock client"
echo commit >&"$lock_fd"
await_events "$LOCK_LOG" locked 1 "the lock client"

echo frame >&"$lock_fd"
await_events "$LOCK_LOG" frame-done 1 "the lock client"
mark=$(wc -l < "$ANDROMEDA_LOG")
"$ANDROMEDA" sleep-signal resume > /dev/null
await_log_since "$mark" 'resume check: every shown output presented a frame'
if tail -n +"$((mark + 1))" "$ANDROMEDA_LOG" | grep -q 'lock surface frame callback unanswered'; then
  echo "a lock surface with answered frame callbacks was reported after resume"
  exit 1
fi

answered=$(events "$LOCK_LOG" frame-done)
"$ANDROMEDA" lock-hide-test on > /dev/null
echo frame >&"$lock_fd"
mark=$(wc -l < "$ANDROMEDA_LOG")
"$ANDROMEDA" sleep-signal resume > /dev/null
await_log_since "$mark" "lock surface frame callback unanswered (.* ms since its last commit, scene node disabled)"
"$ANDROMEDA" lock-hide-test off > /dev/null
await_events "$LOCK_LOG" frame-done $((answered + 1)) "the lock client once shown again"

echo unlock >&"$lock_fd"
await_events "$LOCK_LOG" unlocked 1 "the lock client"
echo "resume check: quiet for a drawing lock, names a stuck one: $(grep -m1 -o "output '[^']*': lock surface frame callback unanswered.*" "$ANDROMEDA_LOG")"
