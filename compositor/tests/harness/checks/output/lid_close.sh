#!/usr/bin/env bash
# harness: outputs=1
# With lid_close = "disable" turned on in Settings, a closed lid takes the built-in panel off the desktop while another
# display is on it, and an open lid puts it back. By default the lid changes nothing. The hold survives a config reload, a display property save and a full output-management apply, and never
# reaches displays.toml, the saved layouts or the session's enable choices. With lid_close = "keep", or with no
# other display, the panel stays on. A hotplug back to a matching saved layout restores nothing, and a mirroring panel
# is never held.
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

# The first settle waits for the pending apply; the lid hold pass it schedules runs before the second is read, so the
# second waits for any apply that pass starts.
settled() {
  "$ANDROMEDA" settle > /dev/null
  "$ANDROMEDA" settle > /dev/null
}

stays() {
  settled
  enabled_is "$1" "$2" "$3"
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
stays eDP-9 true "lid closed before lid_close is turned on"
"$ANDROMEDA" lid-test open > /dev/null
"$DESKTOP" property-set eDP-9 lid_close disable > /dev/null

lid_hold_is() {
  local got=
  for _ in $(seq 40); do
    got=$("$DESKTOP" properties-state | grep '^eDP-9 lid_hold=' | cut -d= -f2- || true)
    [[ $got == "$1" ]] && return 0
    sleep 0.1
  done
  echo "$2: eDP-9 lid_hold is '$got', expected '$1'"
  exit 1
}

lid_hold_is "" "lid open"
"$ANDROMEDA" lid-test closed > /dev/null
enabled_is eDP-9 false "lid closed with HEADLESS-1 on"
enabled_is HEADLESS-1 true "lid closed"
lid_hold_is 1 "lid closed with HEADLESS-1 on"

"$ANDROMEDA" msg config-reload > /dev/null
stays eDP-9 false "after a config reload"
"$DESKTOP" property-set HEADLESS-1 tearing true > /dev/null
stays eDP-9 false "after saving a display property"
"$OUTPUT_MANAGEMENT" apply enable HEADLESS-1 0 0 > /dev/null
stays eDP-9 false "after an apply of every head"
nothing_saved_off "while held"

# Back to the same set of displays, the saved layout already matches: no restore runs for the held panel.
settled
mark=$(wc -l < "$ANDROMEDA_LOG")
"$ANDROMEDA" output-create HEADLESS-2 > /dev/null
"$ANDROMEDA" output-destroy HEADLESS-2 > /dev/null
settled
if tail -n +"$((mark + 1))" "$ANDROMEDA_LOG" | grep -q "restoring their saved layout"; then
  echo "a restore ran for a layout the held panel already matches:"
  tail -n +"$((mark + 1))" "$ANDROMEDA_LOG" | grep -i "output\|lid" | sed 's/^/  | /'
  exit 1
fi
enabled_is eDP-9 false "after the hotplug"

"$ANDROMEDA" lid-test open > /dev/null
enabled_is eDP-9 true "lid opened"
lid_hold_is "" "lid opened"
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
# The panel is off already, so no output event follows the lid: a bound client still hears lid_hold change.
readonly WATCH_LOG=$ANDROMEDA_RUNTIME_DIR/properties-watch.log
"$DESKTOP" properties-watch > "$WATCH_LOG" &
watcher=$!
trap 'kill "$watcher" 2> /dev/null || true' EXIT
watched_lid_hold_is() {
  local got=
  for _ in $(seq 40); do
    got=$(grep '^eDP-9 lid_hold=' "$WATCH_LOG" | tail -n 1 || true)
    [[ -n $got && ${got#*=} == "$1" ]] && return 0
    sleep 0.1
  done
  echo "$2: the bound client last heard '$got', expected eDP-9 lid_hold=$1"
  exit 1
}
watched_lid_hold_is "" "the panel off with the lid open"
"$ANDROMEDA" lid-test closed > /dev/null
watched_lid_hold_is 1 "lid closed with the panel already off"
"$ANDROMEDA" lid-test open > /dev/null
watched_lid_hold_is "" "lid opened with the panel already off"
kill "$watcher"
stays eDP-9 false "a lid cycle after the user turned the panel off"

# A panel that mirrors HEADLESS-1 is not on the desktop, so the lid does not hold it: a closed lid and a layout restore
# keep the mirror and its saved key.
"$OUTPUT_MANAGEMENT" apply enable eDP-9 1920 0 > /dev/null
enabled_is eDP-9 true "the panel on again"
"$DESKTOP" mirror eDP-9 HEADLESS-1
for _ in $(seq 40); do
  [[ $("$DESKTOP" state | grep '^eDP-9 ' || true) == "eDP-9 HEADLESS-1" ]] && break
  sleep 0.1
done
mirror=$("$DESKTOP" state | grep '^eDP-9 ' || true)
[[ $mirror == "eDP-9 HEADLESS-1" ]] || { echo "the panel's mirror did not start: '$mirror'"; exit 1; }
# A hotplug re-applies the configured mirrors, so the saved key must be in the loaded config first.
saved_mirror() { grep -A20 '^\[output.eDP-9\]' "$SAVED" | grep -qE "^mirror = ['\"]HEADLESS-1['\"]"; }
for _ in $(seq 40); do saved_mirror && break; sleep 0.1; done
"$ANDROMEDA" msg config-reload > /dev/null
settled
"$ANDROMEDA" lid-test closed > /dev/null
"$ANDROMEDA" output-create HEADLESS-2 > /dev/null
"$ANDROMEDA" output-destroy HEADLESS-2 > /dev/null
settled
mirror=$("$DESKTOP" state | grep '^eDP-9 ' || true)
[[ $mirror == "eDP-9 HEADLESS-1" ]] || { echo "the lid ended the panel's mirror: '$mirror'"; exit 1; }
if ! saved_mirror; then
  echo "displays.toml lost the panel's mirror:"
  sed 's/^/  | /' "$SAVED"
  exit 1
fi

echo "the lid holds the built-in panel off without saving the hold"
