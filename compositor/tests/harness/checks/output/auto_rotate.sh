#!/usr/bin/env bash
# harness: outputs=1
# A built-in panel turns with the computer while it is used as a tablet, the display right of it stays next to it, and
# laptop use brings back what the user chose. The turn never reaches displays.toml or the saved layouts, also when the
# user changes something else meanwhile. The lock holds the panel, a transform picked by hand holds until the next
# turn, and auto_rotate = "never" and "always" do what they say. Without a sensor nothing is offered.
set -euo pipefail

readonly OUTPUT_MANAGEMENT=${ANDROMEDA_OUTPUT_MANAGEMENT_CLIENT:-./build-debug/tests/output-management-client}
readonly DESKTOP=${ANDROMEDA_DESKTOP_CLIENT:-./build-debug/tests/desktop-client}
readonly SAVED=$(dirname "$ANDROMEDA_CONFIG")/displays.toml
readonly LAYOUTS=$ANDROMEDA_RUNTIME_DIR/xdg-state/andromeda/display-layouts.json
printf '\n[include.optional]\nfiles = ["displays.toml"]\n' >> "$ANDROMEDA_CONFIG"
"$ANDROMEDA" msg config-reload > /dev/null

field() { "$ANDROMEDA" outputs --json | jq -r --arg n "$1" ".[] | select(.name == \$n) | $2"; }

# Every change lands through an apply that a pass schedules: wait for the value, then for the queue.
is() {
  local got=
  for _ in $(seq 40); do
    got=$(field "$1" "$2")
    if [[ $got == "$3" ]]; then
      "$ANDROMEDA" settle > /dev/null
      got=$(field "$1" "$2")
      [[ $got == "$3" ]] && return 0
    fi
    sleep 0.1
  done
  echo "$4: $1 $2 is '$got', expected '$3'"
  exit 1
}

stays() {
  "$ANDROMEDA" settle > /dev/null
  "$ANDROMEDA" settle > /dev/null
  is "$@"
}

property_is() {
  local got=
  for _ in $(seq 40); do
    got=$("$DESKTOP" properties-state | grep "^eDP-9 $1=" | cut -d= -f2- || true)
    [[ $got == "$2" ]] && return 0
    sleep 0.1
  done
  echo "$3: eDP-9 $1 is '$got', expected '$2'"
  exit 1
}

nothing_saved() {
  if grep -A8 '^\[output.eDP-9\]' "$SAVED" 2> /dev/null | grep -q '^transform'; then
    echo "$1: displays.toml saved the turn:"
    sed 's/^/  | /' "$SAVED"
    exit 1
  fi
  if [[ -f $LAYOUTS ]] && jq -e '.layouts[].outputs[] | select(.name == "eDP-9" and (.transform // 0) != 0)' "$LAYOUTS" > /dev/null; then
    echo "$1: a saved layout holds the turn:"
    sed 's/^/  | /' "$LAYOUTS"
    exit 1
  fi
}

turn() { "$ANDROMEDA" turn-test "$1" > /dev/null; }

# output-management-client gives every head without a mode list 1280x720.
"$ANDROMEDA" output-create eDP-9 1280x720 > /dev/null
"$ANDROMEDA" settle > /dev/null
"$OUTPUT_MANAGEMENT" apply enable eDP-9 0 0 > /dev/null
"$OUTPUT_MANAGEMENT" apply enable HEADLESS-1 1280 0 > /dev/null
is HEADLESS-1 .position.x 1280 "side by side"
property_is rotation "" "without a sensor"
if "$ANDROMEDA" msg rotation-lock-toggle > /dev/null 2>&1; then
  echo "the rotation lock was accepted without a sensor"
  exit 1
fi

turn laptop
turn left
property_is rotation ready "a sensor, laptop use"
stays eDP-9 .transform normal "held sideways in laptop use"

turn tablet
is eDP-9 .transform 90 "left edge up as a tablet"
is eDP-9 .turned true "left edge up as a tablet"
is eDP-9 '"\(.logical_size.width)x\(.logical_size.height)"' 720x1280 "left edge up as a tablet"
is HEADLESS-1 .position.x 720 "beside the turned panel"
is HEADLESS-1 .transform normal "beside the turned panel"
property_is rotation on "as a tablet"
turn bottom
is eDP-9 .transform 180 "upside down"
is HEADLESS-1 .position.x 1280 "upside down"
turn right
is eDP-9 .transform 270 "right edge up"
turn unknown
stays eDP-9 .transform 270 "lying flat"
nothing_saved "turned"

# Something else changes in Settings while the panel is turned.
"$DESKTOP" property-set HEADLESS-1 tearing true > /dev/null
stays eDP-9 .transform 270 "after saving a display property"
"$OUTPUT_MANAGEMENT" apply enable HEADLESS-1 720 40 > /dev/null
stays eDP-9 .transform 270 "after placing the other display"
is HEADLESS-1 .position.x 720 "placed beside the turned panel"
nothing_saved "after placing the other display"

turn laptop
is eDP-9 .transform normal "back in laptop use"
is eDP-9 .turned false "back in laptop use"
is HEADLESS-1 '"\(.position.x),\(.position.y)"' 1280,40 "back in laptop use"
nothing_saved "back in laptop use"

# The lock.
turn left
turn tablet
is eDP-9 .transform 90 "before the lock"
"$ANDROMEDA" msg rotation-lock-toggle > /dev/null
property_is rotation_lock 90 "locked"
turn top
stays eDP-9 .transform 90 "locked and turned"
property_is rotation on "locked"
turn laptop
is eDP-9 .transform normal "locked, back in laptop use"
turn tablet
is eDP-9 .transform 90 "locked, a tablet again"
"$ANDROMEDA" msg rotation-lock-toggle > /dev/null
property_is rotation_lock "" "unlocked"
is eDP-9 .transform normal "unlocked with the top up"

# A transform picked by hand.
turn left
is eDP-9 .transform 90 "before a transform by hand"
OUTPUT_MANAGEMENT_TRANSFORM=2 "$OUTPUT_MANAGEMENT" apply enable eDP-9 > /dev/null
stays eDP-9 .transform 180 "picked by hand"
turn right
is eDP-9 .transform 270 "turned after picking by hand"
turn laptop
is eDP-9 .transform 180 "the picked one in laptop use"
OUTPUT_MANAGEMENT_TRANSFORM=0 "$OUTPUT_MANAGEMENT" apply enable eDP-9 > /dev/null
is eDP-9 .transform normal "picked back"

"$DESKTOP" property-set eDP-9 auto_rotate always > /dev/null
is eDP-9 .transform 270 "always, in laptop use"
"$DESKTOP" property-set eDP-9 auto_rotate never > /dev/null
is eDP-9 .transform normal "never"
turn tablet
stays eDP-9 .transform normal "never, as a tablet"
property_is rotation ready "never"

echo "a built-in panel turns with the computer, saves nothing of it, and obeys the lock, the hand and auto_rotate"
