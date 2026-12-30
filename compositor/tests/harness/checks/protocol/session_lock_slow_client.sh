#!/usr/bin/env bash
# harness: alone
# harness: outputs=1
# A lock client that never draws leaves the desktop visible only for the short default wait: the session is locked
# behind the compositor's blank within a second.
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"

readonly LOCK_CLIENT="${ANDROMEDA_LOCK_CLIENT:-./build-debug/tests/lock-client}"
readonly LOCK_LOG="$ANDROMEDA_RUNTIME_DIR/lock-client.log"
readonly LOCK_FIFO="$ANDROMEDA_RUNTIME_DIR/lock-control"

mkfifo "$LOCK_FIFO"
exec {lock_fd}<> "$LOCK_FIFO"
"$LOCK_CLIENT" --defer-commit <&"$lock_fd" > "$LOCK_LOG" 2>&1 &
await_events "$LOCK_LOG" configured 1 "the lock request"
start=$(date +%s%3N)
await_lines "$LOCK_LOG" locked 1 0.02
took=$(($(date +%s%3N) - start))
if ((took > 1000)); then
  echo "the desktop stayed visible for $took ms after the lock request"
  exit 1
fi
grep -q 'lock surfaces were not ready' "$ANDROMEDA_LOG"

echo unlock >&"$lock_fd"
await_events "$LOCK_LOG" unlocked 1 "the unlock"
echo "a lock client that never drew was locked behind the blank after $took ms"
