#!/usr/bin/env bash
# harness: outputs=1
# A closed lid takes the built-in panel off the desktop while another display is on it, and an open lid puts it
# back. The hold survives a config reload, a display property save and a full output-management apply, and never
# reaches displays.toml, the saved layouts or the session's enable choices. With lid_close = "keep", or with no
# other display, the panel stays on.
set -euo pipefail

readonly OUTPUT_MANAGEMENT=${ANDROMEDA_OUTPUT_MANAGEMENT_CLIENT:-./build-debug/tests/output-management-client}
readonly DESKTOP=${ANDROMEDA_DESKTOP_CLIENT:-./build-debug/tests/desktop-client}
readonly SAVED=$(dirname "$ANDROMEDA_CONFIG")/displays.toml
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

# Long enough for a wrongly queued apply to land: the hold must still be in place after it.
stays() {
  for _ in $(seq 10); do
    enabled_is "$1" "$2" "$3"
    sleep 0.05
  done
}

nothing_saved_off() {
  if grep -A8 "^\[output.eDP-9\]" "$SAVED" 2> /dev/null | grep -q '^enabled = false'; then
    echo "$1: displays.toml saved the held panel off:"
    sed 's/^/  | /' "$SAVED"
    exit 1
  fi
  if [[ -f $LAYOUTS ]] && jq -e '.layouts[].outputs[] | select(.name == "eDP-9" and .enabled == false)' "$LAYOUTS" > /dev/null; then
    echo "$1: a saved layout holds the panel off:"
    sed 's/^/  | /' "$LAYOUTS"
    exit 1
  fi
}

"$ANDROMEDA" output-create eDP-9 > /dev/null
enabled_is eDP-9 true "a new panel"
"$OUTPUT_MANAGEMENT" apply enable eDP-9 1920 0 > /dev/null
enabled_is eDP-9 true "after placing the panel"

"$ANDROMEDA" lid-test closed > /dev/null
enabled_is eDP-9 false "lid closed with HEADLESS-1 on"
enabled_is HEADLESS-1 true "lid closed"

"$ANDROMEDA" msg config-reload > /dev/null
stays eDP-9 false "after a config reload"
"$DESKTOP" property-set HEADLESS-1 tearing true > /dev/null
stays eDP-9 false "after saving a display property"
"$OUTPUT_MANAGEMENT" apply enable HEADLESS-1 0 0 > /dev/null
stays eDP-9 false "after an apply of every head"
nothing_saved_off "while held"

"$ANDROMEDA" lid-test open > /dev/null
enabled_is eDP-9 true "lid opened"
nothing_saved_off "after the lid opened"

"$ANDROMEDA" lid-test closed > /dev/null
enabled_is eDP-9 false "lid closed again"
"$ANDROMEDA" output-destroy HEADLESS-1 > /dev/null
enabled_is eDP-9 true "the other display unplugged"
"$ANDROMEDA" output-create HEADLESS-1 > /dev/null
enabled_is eDP-9 false "the other display plugged back in"
"$ANDROMEDA" lid-test open > /dev/null
enabled_is eDP-9 true "lid opened after the replug"
nothing_saved_off "after the replug"

"$DESKTOP" property-set eDP-9 lid_close keep > /dev/null
"$ANDROMEDA" lid-test closed > /dev/null
stays eDP-9 true "lid closed with lid_close = keep"
"$DESKTOP" property-set eDP-9 lid_close disable > /dev/null
enabled_is eDP-9 false "lid_close back to disable with the lid closed"
"$ANDROMEDA" lid-test open > /dev/null
enabled_is eDP-9 true "lid opened at the end"

# A panel the user turned off stays off when the lid opens.
"$OUTPUT_MANAGEMENT" apply disable eDP-9 > /dev/null
enabled_is eDP-9 false "the user turned the panel off"
"$ANDROMEDA" lid-test closed > /dev/null
"$ANDROMEDA" lid-test open > /dev/null
stays eDP-9 false "a lid cycle after the user turned the panel off"

echo "the lid holds the built-in panel off without saving the hold"
