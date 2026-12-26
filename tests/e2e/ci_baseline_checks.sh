#!/usr/bin/env bash
# Only on this test branch: which compositor checks already fail on next in this container, and why.
set -uo pipefail
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
log=$(mktemp)
bash "$ROOT/compositor/tests/harness/check.sh" "$ROOT/compositor/build-debug/andromeda" \
  drag/ input/pointer_modifiers input/typing_language input/keyboard protocol/xwayland xwayland protocol/session_lock \
  session/restart_lock -v -j 4 > "$log" 2>&1
rc=$?
# The job log keeps 20 lines of a failed script: each failed check on one of them.
sed 's/\x1b\[[0-9;]*m//g' "$log" | awk '
  /^ *(PASS|FAIL|SKIP) /{ if (keep) print line; keep = ($1 == "FAIL"); line = $2; next }
  keep && /│/{ sub(/^ *│ */, ""); line = line " | " $0 }
  /failed ·/{ if (keep) print line; keep = 0; print }
  /slowest:/{ if (keep) print line; keep = 0 }' | cut -c 1-390 | tail -n 19
exit "$rc"
