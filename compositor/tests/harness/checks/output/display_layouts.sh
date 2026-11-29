#!/usr/bin/env bash
# harness: outputs=2
# Each set of connected displays keeps the layout last applied to it: an unplug brings back the pair's arrangement,
# a replug the trio's. A restore leaves displays.toml as the user last applied it.
set -euo pipefail

readonly OUTPUT_MANAGEMENT=${ANDROMEDA_OUTPUT_MANAGEMENT_CLIENT:-./build-debug/tests/output-management-client}
readonly SAVED=$(dirname "$ANDROMEDA_CONFIG")/displays.toml
printf '\n[include.optional]\nfiles = ["displays.toml"]\n' >> "$ANDROMEDA_CONFIG"
"$ANDROMEDA" msg config-reload > /dev/null

position_is() {
  local position=
  for _ in $(seq 40); do
    position=$("$ANDROMEDA" outputs --json | jq -r --arg n "$1" '.[] | select(.name == $n) | "\(.position.x),\(.position.y)"')
    [[ $position == "$2" ]] && return 0
    sleep 0.1
  done
  echo "$3: $1 is at '$position', expected $2"
  exit 1
}

saved_position_is() {
  for _ in $(seq 40); do
    grep -A8 '^\[output.HEADLESS-2\]' "$SAVED" 2> /dev/null | grep -qE "^position = \[ ?$1, $2 ?\]" && return 0
    sleep 0.1
  done
  echo "displays.toml does not hold HEADLESS-2 at $1,$2:"
  sed 's/^/  | /' "$SAVED"
  exit 1
}

"$OUTPUT_MANAGEMENT" apply enable HEADLESS-2 0 720 > /dev/null
position_is HEADLESS-2 0,720 "after the pair's apply"

"$ANDROMEDA" output-create HEADLESS-3 > /dev/null
position_is HEADLESS-2 0,720 "an unseen trio keeps each display's place"
"$OUTPUT_MANAGEMENT" apply enable HEADLESS-2 2560 0 > /dev/null
position_is HEADLESS-2 2560,0 "after the trio's apply"
saved_position_is 2560 0

"$ANDROMEDA" output-destroy HEADLESS-3 > /dev/null
position_is HEADLESS-2 0,720 "after the unplug"
saved_position_is 2560 0

"$ANDROMEDA" output-create HEADLESS-3 > /dev/null
position_is HEADLESS-2 2560,0 "after the replug"

echo "each set of displays gets back the layout last applied to it"
