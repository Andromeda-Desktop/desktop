#!/usr/bin/env bash
# harness: outputs=1
# An apply that turns HEADLESS-1 off reads the held panel's off head after HEADLESS-1 is already off: that head is still
# the lid hold, not a user choice, so the panel comes back. No displays.toml is included, so no config reload clears a
# wrong enable choice.
set -euo pipefail

readonly OUTPUT_MANAGEMENT=${ANDROMEDA_OUTPUT_MANAGEMENT_CLIENT:-./build-debug/tests/output-management-client}
printf '\n[output.eDP-9]\nlid_close = "disable"\n' >> "$ANDROMEDA_CONFIG"
"$ANDROMEDA" msg config-reload > /dev/null

enabled_is() {
  local state=
  for _ in $(seq 40); do
    state=$("$ANDROMEDA" outputs --json | jq -r --arg n "$1" '.[] | select(.name == $n) | .enabled')
    [[ $state == "$2" ]] && return 0
    sleep 0.1
  done
  echo "$3: $1 enabled is '$state', expected $2"
  exit 1
}

"$ANDROMEDA" output-create eDP-9 > /dev/null
"$OUTPUT_MANAGEMENT" apply enable eDP-9 1920 0 > /dev/null
enabled_is eDP-9 true "after placing the panel"
"$ANDROMEDA" lid-test closed > /dev/null
enabled_is eDP-9 false "lid closed with HEADLESS-1 on"

"$OUTPUT_MANAGEMENT" apply disable HEADLESS-1 > /dev/null
enabled_is eDP-9 true "HEADLESS-1 turned off while the panel was held"
"$OUTPUT_MANAGEMENT" apply enable HEADLESS-1 0 0 > /dev/null
enabled_is eDP-9 false "HEADLESS-1 back on with the lid closed"

echo "an off head of a held panel is the hold, in any head order"
