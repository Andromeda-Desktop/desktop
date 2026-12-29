#!/usr/bin/env bash
# input.touch.enabled = false turns a pretend touchscreen off at once and in settings.toml, and leaves the mouse on. With
# no mouse or touchpad connected touch comes back by itself, so nobody is locked out; a new mouse turns it off again. A
# touchpad that is switched off counts as none, and a folded 2-in-1 keeps touch whatever is connected.
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"

readonly DESKTOP=${ANDROMEDA_DESKTOP_CLIENT:-./build-debug/tests/desktop-client}
readonly SAVED=$(dirname "$ANDROMEDA_CONFIG")/settings.toml
trap '"$ANDROMEDA" touch-test screen off; "$ANDROMEDA" touch-test mouse off; "$ANDROMEDA" touch-test touchpad off; "$ANDROMEDA" turn-test laptop; rm -f "$SAVED"; "$ANDROMEDA" msg config-reload > /dev/null' EXIT

window() { "$ANDROMEDA" windows --json | jq -c --arg title "$1" '.[] | select(.title == $title)'; }
for title in touch-left touch-right; do
  "$ANDROMEDA_FRACTIONAL_CLIENT" "$title" 480 300 > /dev/null 2>&1 &
  for _ in $(seq 40); do [[ -n $(window "$title") ]] && break; sleep 0.05; done
done
"$ANDROMEDA" settle > /dev/null

# tap TITLE: a finger on the middle of that window.
tap() {
  local at
  at=$(window "$1" | jq -r '"\((.x + .w / 2) / 1280) \((.y + .h / 2) / 720)"')
  "$ANDROMEDA" touch-test tap $at > /dev/null
  "$ANDROMEDA" settle > /dev/null
}
expect_focus() {
  local got
  got=$("$ANDROMEDA" windows --json | jq -r '.[] | select(.focused) | .title')
  [[ $got == "$1" ]] || { echo "$2: the focus is on '$got', not on '$1'"; exit 1; }
}
devices() { "$DESKTOP" settings-devices | sort | paste -sd ' '; }

# Touch without a mouse is tablet use too, half a second later; the switch says laptop so only the devices count.
"$ANDROMEDA" turn-test laptop > /dev/null
"$ANDROMEDA" touch-test screen on > /dev/null
"$ANDROMEDA" touch-test mouse on > /dev/null
[[ $(devices) == *"mouse:harness mouse"*"touch:harness touchscreen"* ]] || { echo "devices: $(devices)"; exit 1; }
tap touch-left
expect_focus touch-left "touch is on"

# await_setting KEY "VALUE[ customized]": until the compositor reports it.
await_setting() {
  local got
  for _ in $(seq 40); do
    got=$("$DESKTOP" settings-state | grep "^$1=" || true)
    [[ $got == "$1=$2" ]] && return 0
    sleep 0.1
  done
  echo "expected '$1=$2', got '$got'"
  exit 1
}
"$DESKTOP" settings-set input.touch.enabled false
await_setting input.touch.enabled "false customized"
# A setting applies before it is on disk.
saved_off() { grep -A1 '^\[input.touch\]' "$SAVED" 2> /dev/null | grep -q '^enabled = false'; }
await_until 100 0.05 saved_off || { cat "$SAVED"; exit 1; }
tap touch-right
expect_focus touch-left "touch is off"
at=$(window touch-right | jq -r '"\(.x + .w / 2 | floor) \(.y + .h / 2 | floor)"')
"$ANDROMEDA_POINTER_CLIENT" 1280 720 move $at click 272
"$ANDROMEDA" settle > /dev/null
expect_focus touch-right "the mouse still works"

"$ANDROMEDA" touch-test mouse off > /dev/null
tap touch-left
expect_focus touch-left "touch is back without a mouse"
"$ANDROMEDA" touch-test mouse on > /dev/null
tap touch-right
expect_focus touch-left "a new mouse turns touch off again"

"$ANDROMEDA" turn-test tablet > /dev/null
tap touch-right
expect_focus touch-right "a folded 2-in-1 keeps touch"
"$ANDROMEDA" turn-test laptop > /dev/null
tap touch-left
expect_focus touch-right "unfolded, touch is off again"

"$ANDROMEDA" touch-test mouse off > /dev/null
"$ANDROMEDA" touch-test touchpad on > /dev/null
[[ $(devices) == *"touchpad:harness touchpad"* ]] || { echo "devices: $(devices)"; exit 1; }
tap touch-left
expect_focus touch-right "a touchpad is enough to leave touch off"
"$DESKTOP" settings-set input.touchpad.enabled false
await_setting input.touchpad.enabled "false customized"
tap touch-left
expect_focus touch-left "touch is back with the touchpad switched off"
"$DESKTOP" settings-set input.touchpad.enabled ""
await_setting input.touchpad.enabled true
tap touch-right
expect_focus touch-left "the touchpad is on again, so touch is off"

"$DESKTOP" settings-set input.touch.enabled ""
await_setting input.touch.enabled true
tap touch-right
expect_focus touch-right "touch is switched on again"
