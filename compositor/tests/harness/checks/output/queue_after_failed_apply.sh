#!/usr/bin/env bash
# harness: outputs=3
# A queued output-management apply that fails before its draw (a new scale for a sleeping display) is answered, and the
# action queued behind it still runs.
set -euo pipefail

readonly OUTPUT_MANAGEMENT=${ANDROMEDA_OUTPUT_MANAGEMENT_CLIENT:-./build-debug/tests/output-management-client}

"$ANDROMEDA" msg dpms-off:HEADLESS-2 > /dev/null
timeout 10 "$ANDROMEDA" settle > /dev/null
"$ANDROMEDA" stall-submit 3000 > /dev/null
OUTPUT_MANAGEMENT_SCALE=2 timeout 10s "$OUTPUT_MANAGEMENT" apply enable HEADLESS-2 > /dev/null 2>&1 &
apply=$!
sleep 0.3 # real time: the apply reaches the compositor and waits on the stalled submit; no IPC reports it
timeout 10s "$ANDROMEDA" msg output-disable:HEADLESS-3 > /dev/null \
  || { echo "output-disable queued behind a failing apply got no answer in 10 s"; exit 1; }

status=0
wait "$apply" || status=$?
[[ $status -eq 1 ]] || { echo "the apply for the sleeping display ended with $status, want 1 (failed)"; exit 1; }
grep -q "rejecting output-management property changes for DPMS-off output 'HEADLESS-2'" "$ANDROMEDA_LOG" \
  || { echo "the first apply did not fail for the sleeping display"; exit 1; }
enabled=$("$ANDROMEDA" outputs --json | jq -r '.[] | select(.name == "HEADLESS-3") | .enabled')
[[ $enabled == false ]] || { echo "HEADLESS-3 is still on after output-disable replied"; exit 1; }
echo "an action queued behind an apply that failed at its start still ran"
