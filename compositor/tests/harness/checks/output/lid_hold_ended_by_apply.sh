#!/usr/bin/env bash
# harness: outputs=1
# With the lid closed and the panel held, the user turns the last other display off. That apply ends the hold, so the
# panel comes back; the layout saved for the set must keep the panel on, as the hold never was the user's choice. A
# layout that saved it off would turn every display off at the next replug of that set.
set -euo pipefail

readonly OUTPUT_MANAGEMENT=${ANDROMEDA_OUTPUT_MANAGEMENT_CLIENT:-./build-debug/tests/output-management-client}
readonly DESKTOP=${ANDROMEDA_DESKTOP_CLIENT:-./build-debug/tests/desktop-client}
readonly LAYOUTS=$ANDROMEDA_RUNTIME_DIR/xdg-state/andromeda/display-layouts.json
printf '\n[include.optional]\nfiles = ["displays.toml"]\n' >> "$ANDROMEDA_CONFIG"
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
enabled_is eDP-9 true "a new panel"
"$OUTPUT_MANAGEMENT" apply enable eDP-9 1920 0 > /dev/null
"$DESKTOP" property-set eDP-9 lid_close disable > /dev/null
"$ANDROMEDA" lid-test closed > /dev/null
enabled_is eDP-9 false "lid closed with HEADLESS-1 on"

"$ANDROMEDA" msg output-disable:HEADLESS-1 > /dev/null
enabled_is HEADLESS-1 false "the user turned HEADLESS-1 off"
enabled_is eDP-9 true "the hold ended with the last other display"
"$ANDROMEDA" settle > /dev/null
"$ANDROMEDA" settle > /dev/null

if [[ -f $LAYOUTS ]] && jq -e '.layouts[].outputs[] | select(.name == "eDP-9" and .enabled == false)' "$LAYOUTS" > /dev/null; then
  echo "the layout saved by the apply that ended the hold has the panel off:"
  sed 's/^/  | /' "$LAYOUTS"
  exit 1
fi

echo "an apply that ends the lid hold saves the panel as on"
