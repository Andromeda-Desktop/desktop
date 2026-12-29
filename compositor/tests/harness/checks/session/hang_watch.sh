#!/usr/bin/env bash
# harness: alone
# harness: watchdog
# A restart closes every window. A main loop that the kernel holds for 8 s (a machine out of memory) keeps the session; one
# that hangs by itself for 8 s asks systemd for a restart after 5 to 7 s.
set -euo pipefail
readonly NOTIFY_LOG=$ANDROMEDA_RUNTIME_DIR/notify.log
triggers() { grep -c 'WATCHDOG=trigger' "$NOTIFY_LOG" || true; }

"$ANDROMEDA" stall-frame "8000 kernel" > /dev/null
start=$(( $(date +%s%N) / 1000000 ))
timeout 20 "$ANDROMEDA" settle > /dev/null
held=$(( $(date +%s%N) / 1000000 - start ))
(( held >= 7000 )) || { echo "the loop was held for $held ms, want 8 s"; exit 1; }
[[ $(triggers) == 0 ]] || { echo "a wait in the kernel asked for a restart: $(grep trigger "$NOTIFY_LOG")"; exit 1; }
grep -q 'waiting for the kernel (state D' "$ANDROMEDA_LOG" || { echo "the wait was not logged"; exit 1; }

"$ANDROMEDA" stall-frame 8000 > /dev/null
start=$(( $(date +%s%N) / 1000000 ))
timeout 20 "$ANDROMEDA" settle > /dev/null
[[ $(triggers) == 1 ]] || { echo "$(triggers) restart requests for a hung loop, want 1"; exit 1; }
after=$(awk -v s="$start" '$2 == "WATCHDOG=trigger" { print $1 - s }' "$NOTIFY_LOG")
(( after >= 3000 && after <= 7000 )) || { echo "restart asked after $after ms, want 3 to 7 s"; exit 1; }
echo "an 8 s wait in the kernel kept the session; a hung loop asked for a restart after $after ms"
