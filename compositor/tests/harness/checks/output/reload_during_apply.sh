#!/usr/bin/env bash
# harness: outputs=2
# A config reload during an output-management apply takes effect after it: the apply, which carries the position from
# before, does not overwrite the one the config sets, and a reload replies once that position is live, also when an
# earlier reload already read the change.
set -euo pipefail

readonly OUTPUT_MANAGEMENT=${ANDROMEDA_OUTPUT_MANAGEMENT_CLIENT:-./build-debug/tests/output-management-client}

reloads=()

position() { "$ANDROMEDA" outputs --json | jq -r '.[] | select(.name == "HEADLESS-2") | "\(.position.x) \(.position.y)"'; }

[[ $(position) != "0 1440" ]] || { echo "HEADLESS-2 starts where the reload would put it"; exit 1; }
"$ANDROMEDA" stall-submit 3000 > /dev/null
OUTPUT_MANAGEMENT_SCALE=1.5 timeout 10s "$OUTPUT_MANAGEMENT" apply enable HEADLESS-2 > /dev/null 2>&1 &
apply=$!
sleep 0.3 # real time: the apply reaches the compositor and waits on the stalled submit; no IPC reports it
printf '\n[output.HEADLESS-2]\nposition = [0, 1440]\n' >> "$ANDROMEDA_CONFIG"
for reload in first second; do
  {
    timeout 10s "$ANDROMEDA" msg config-reload > /dev/null || { echo "the $reload reload got no answer in 10 s"; exit 1; }
    [[ $(position) == "0 1440" ]] || { echo "HEADLESS-2 at $(position) when the $reload reload replied, want 0 1440"; exit 1; }
  } &
  reloads+=($!)
  sleep 0.2 # real time: the second reload comes after the first has read the file, and before the submit ends
done
for reload in "${reloads[@]}"; do
  wait "$reload" || exit 1
done
wait "$apply" || { echo "the output-management apply failed"; exit 1; }
timeout 10 "$ANDROMEDA" settle > /dev/null
[[ $(position) == "0 1440" ]] || { echo "HEADLESS-2 at $(position) after the apply, want 0 1440"; exit 1; }
echo "a reload during an output-management apply took effect after it"
