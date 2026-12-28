#!/usr/bin/env bash
# harness: outputs=2
# A config reload while an output-management apply waits in the queue: the position config.toml sets is live afterwards,
# and the apply saves the scale the user chose, not a position from before the reload as if the user had chosen it too.
set -euo pipefail

readonly OUTPUT_MANAGEMENT=${ANDROMEDA_OUTPUT_MANAGEMENT_CLIENT:-./build-debug/tests/output-management-client}
readonly SAVED=$(dirname "$ANDROMEDA_CONFIG")/displays.toml

live() {
  "$ANDROMEDA" outputs --json \
    | jq -r --arg name "$1" '.[] | select(.name == $name) | "\(.scale * 100 | round) \(.position.x) \(.position.y)"'
}

printf '\n[include.optional]\nfiles = ["displays.toml"]\n' >> "$ANDROMEDA_CONFIG"
timeout 10s "$ANDROMEDA" msg config-reload > /dev/null
"$ANDROMEDA" stall-submit 3000 > /dev/null
timeout 10s "$OUTPUT_MANAGEMENT" apply enable HEADLESS-1 > /dev/null 2>&1 &
first=$!
sleep 0.3 # real time: the apply reaches the compositor and waits on the stalled submit; no IPC reports it
OUTPUT_MANAGEMENT_SCALE=1.5 timeout 10s "$OUTPUT_MANAGEMENT" apply enable HEADLESS-2 > /dev/null 2>&1 &
second=$!
sleep 0.3 # real time: the second apply joins the queue
printf '[output.HEADLESS-2]\nposition = [0, 1440]\n' > "$SAVED"
printf '\n[output.HEADLESS-1]\nposition = [0, 2880]\n' >> "$ANDROMEDA_CONFIG"
timeout 10s "$ANDROMEDA" msg config-reload > /dev/null || { echo "config-reload got no answer in 10 s"; exit 1; }
wait "$first" || { echo "the first apply failed"; exit 1; }
wait "$second" || { echo "the queued apply failed"; exit 1; }
for _ in $(seq 40); do
  grep -q '^scale = 1.5' "$SAVED" && break
  sleep 0.1
done
timeout 10 "$ANDROMEDA" settle > /dev/null
grep -q '^scale = 1.5' "$SAVED" || { echo "displays.toml lacks the scale the user chose:"; cat "$SAVED"; exit 1; }
grep -qE '^position = \[ ?0, 1440 ?\]' "$SAVED" || { echo "displays.toml lost the reloaded position:"; cat "$SAVED"; exit 1; }
[[ $(live HEADLESS-1) == "100 0 2880" ]] \
  || { echo "HEADLESS-1 has scale and position '$(live HEADLESS-1)', want '100 0 2880'"; exit 1; }
[[ $(live HEADLESS-2) == "150 "* ]] || { echo "HEADLESS-2 has '$(live HEADLESS-2)', want scale 150"; exit 1; }
echo "a reload behind a queued apply kept its position, and the apply kept its scale"
