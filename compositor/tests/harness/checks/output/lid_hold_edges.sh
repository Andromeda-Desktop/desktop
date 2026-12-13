#!/usr/bin/env bash
# harness: outputs=1
# Edges of the lid hold. A lid pass keeps a third display's mirror and its saved key. A config reload that turns the
# other display off puts the panel back in the same pass, whatever the output order. A lid switch that goes away while
# the session runs releases the hold.
set -euo pipefail

readonly OUTPUT_MANAGEMENT=${ANDROMEDA_OUTPUT_MANAGEMENT_CLIENT:-./build-debug/tests/output-management-client}
readonly DESKTOP=${ANDROMEDA_DESKTOP_CLIENT:-./build-debug/tests/desktop-client}
readonly SAVED=$(dirname "$ANDROMEDA_CONFIG")/displays.toml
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
settled() {
  "$ANDROMEDA" settle > /dev/null
  "$ANDROMEDA" settle > /dev/null
}
mirror_of() { "$DESKTOP" state | grep "^$1 " || true; }

# eDP-9 comes first in the output list, so a reload meets it before HEADLESS-1.
"$ANDROMEDA" output-destroy HEADLESS-1 > /dev/null
"$ANDROMEDA" output-create eDP-9 > /dev/null
"$ANDROMEDA" output-create HEADLESS-1 > /dev/null
"$ANDROMEDA" output-create HEADLESS-2 > /dev/null
"$OUTPUT_MANAGEMENT" apply enable eDP-9 1920 0 > /dev/null
"$DESKTOP" property-set eDP-9 lid_close disable > /dev/null
settled

# A lid pass keeps HEADLESS-2's mirror of HEADLESS-1 and its saved key.
"$DESKTOP" mirror HEADLESS-2 HEADLESS-1
for _ in $(seq 40); do [[ $(mirror_of HEADLESS-2) == "HEADLESS-2 HEADLESS-1" ]] && break; sleep 0.1; done
[[ $(mirror_of HEADLESS-2) == "HEADLESS-2 HEADLESS-1" ]] || { echo "the mirror did not start"; exit 1; }
saved_mirror() { grep -A20 '^\[output.HEADLESS-2\]' "$SAVED" | grep -qE "^mirror = ['\"]HEADLESS-1['\"]"; }
for _ in $(seq 40); do saved_mirror && break; sleep 0.1; done
"$ANDROMEDA" lid-test closed > /dev/null
enabled_is eDP-9 false "lid closed"
"$ANDROMEDA" lid-test open > /dev/null
enabled_is eDP-9 true "lid opened"
settled
[[ $(mirror_of HEADLESS-2) == "HEADLESS-2 HEADLESS-1" ]] || { echo "a lid pass ended HEADLESS-2's mirror"; exit 1; }
saved_mirror || { echo "a lid pass erased HEADLESS-2's saved mirror:"; sed 's/^/  | /' "$SAVED"; exit 1; }
"$DESKTOP" clear HEADLESS-2 > /dev/null
"$ANDROMEDA" output-destroy HEADLESS-2 > /dev/null
settled

# A lid switch that goes away while the session runs releases the hold.
"$ANDROMEDA" lid-test closed > /dev/null
enabled_is eDP-9 false "lid closed again"
"$ANDROMEDA" lid-test gone > /dev/null
enabled_is eDP-9 true "the lid switch went away"
# A lid switch that comes back open never takes the panel off, not even for one pass.
mark=$(wc -l < "$ANDROMEDA_LOG")
"$ANDROMEDA" lid-test open > /dev/null
settled
if tail -n +"$((mark + 1))" "$ANDROMEDA_LOG" | grep -q "eDP-9': lid closed, taking the panel off"; then
  echo "a lid switch that came back open took the panel off:"
  tail -n +"$((mark + 1))" "$ANDROMEDA_LOG" | grep -i "lid" | sed 's/^/  | /'
  exit 1
fi
enabled_is eDP-9 true "a lid switch came back open"
"$ANDROMEDA" lid-test gone > /dev/null
"$ANDROMEDA" lid-test closed > /dev/null
enabled_is eDP-9 false "a lid switch came back closed"

# A libinput suspend keeps the hold. A resume whose lid switch comes back closed keeps it; one without a lid switch
# releases it after the grace.
"$ANDROMEDA" lid-test suspend > /dev/null
"$ANDROMEDA" lid-test resume > /dev/null
"$ANDROMEDA" lid-test closed > /dev/null
sleep 2.5 # real time: past the 2 s resume grace
settled
enabled_is eDP-9 false "a lid switch came back closed after a resume"
"$ANDROMEDA" lid-test suspend > /dev/null
settled
enabled_is eDP-9 false "a libinput suspend"
"$ANDROMEDA" lid-test resume > /dev/null
enabled_is eDP-9 false "a resume, inside the grace"
sleep 2.5 # real time: past the 2 s resume grace
enabled_is eDP-9 true "a resume with no lid switch"
"$ANDROMEDA" lid-test closed > /dev/null
enabled_is eDP-9 false "a lid switch came back closed after the grace"

# The reload turns HEADLESS-1 off and the panel on in one pass: no later lid pass puts it back.
mark=$(wc -l < "$ANDROMEDA_LOG")
printf '\n[output.HEADLESS-1]\nenabled = false\n' >> "$ANDROMEDA_CONFIG"
"$ANDROMEDA" msg config-reload > /dev/null
settled
enabled_is eDP-9 true "the reload turned HEADLESS-1 off"
if tail -n +"$((mark + 1))" "$ANDROMEDA_LOG" | grep -q "lid hold released"; then
  echo "the reload left no display on until a later lid pass:"
  tail -n +"$((mark + 1))" "$ANDROMEDA_LOG" | grep -i "output\|lid" | sed 's/^/  | /'
  exit 1
fi

echo "the lid hold keeps mirrors, follows a reload in one pass and ends with its lid switch"
