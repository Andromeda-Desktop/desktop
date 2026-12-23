#!/usr/bin/env bash
# Deck scrolling: a horizontal finger travel drags the cards along with the fingers and selects the desktop it reaches
# on release, a vertical one does nothing, and a wheel notch of either axis steps one desktop. The headless backend has
# no touchpad gestures, so this is the finger-scroll stream that the three-finger swipe shares its navigation with.
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"

cat >> "$ANDROMEDA_CONFIG" <<'EOF'

[output."HEADLESS-1"]
workspaces = 6

[overview]
style = "deck"
background_blur = false

[animation]
enabled = false
EOF
"$ANDROMEDA" msg config-reload > /dev/null
"$ANDROMEDA" settle > /dev/null

readonly GREEN='r < 0.4 && g > 0.7 && b < 0.4'
readonly SHOT="$ANDROMEDA_RUNTIME_DIR/deck-gesture.png"
active() { "$ANDROMEDA" workspaces --json | jq -r '.[] | select(.output == "HEADLESS-1" and .active) | .index'; }
expect_active() {
  [[ $(active) == "$1" ]] || { echo "$2: desktop $(active) is active, expected $1"; exit 1; }
}
await_active_desktop() {
  await_until "$AWAIT_TRIES" "$AWAIT_STEP" _active_is "$1" || { echo "$2: desktop $(active) is active, expected $1"; exit 1; }
}
_active_is() { [[ $(active) == "$1" ]]; }
centre_green() {
  grim -o HEADLESS-1 "$SHOT"
  "$ANDROMEDA_PIXEL_PROBE" "$SHOT" count "$GREEN" '200x100+540+310'
}
pointer() { "$ANDROMEDA_POINTER_CLIENT" 1280 720 "$@"; }

FILL_COLOR=0xFFE04040 "$ANDROMEDA_UNMAP_CLIENT" gesture-a 700 450 > /dev/null 2>&1 &
await_count 1
"$ANDROMEDA" msg workspace-switch:2 > /dev/null
FILL_COLOR=0xFF40E040 "$ANDROMEDA_UNMAP_CLIENT" gesture-b 700 450 > /dev/null 2>&1 &
await_count 2
"$ANDROMEDA" msg workspace-switch:3 > /dev/null
FILL_COLOR=0xFF4040E0 "$ANDROMEDA_UNMAP_CLIENT" gesture-c 700 450 > /dev/null 2>&1 &
await_count 3
"$ANDROMEDA" msg workspace-switch:2 > /dev/null
pointer move 640 360
"$ANDROMEDA" msg overview-open > /dev/null
"$ANDROMEDA" settle > /dev/null

before=$(centre_green)
((before >= 15000)) || { echo "desktop 2 is not in the centre to start with: $before green pixels"; exit 1; }

# The fingers hold the cards: while they rest on the pad the centre has left desktop 2, which is not selected before the
# release. The cards are drawn from the events alone (no animation runs), so one settle shows the held state.
pointer_hold 1280 720 axis horizontal 210 pause 600 -- axis-stop horizontal
"$ANDROMEDA" settle > /dev/null
held=$(centre_green)
expect_active 2 "a horizontal finger travel before its release"
pointer_release
((held < before - 5000)) || { echo "a horizontal finger travel did not drag the cards: $held green pixels left in the centre of $before"; exit 1; }
await_active_desktop 3 "a horizontal finger travel"

pointer axis vertical 210 pause 300 axis-stop vertical
"$ANDROMEDA" settle > /dev/null
expect_active 3 "a vertical finger travel"

pointer axis horizontal -210 pause 300 axis-stop horizontal
await_active_desktop 2 "a horizontal finger travel back"

pointer notch 1
"$ANDROMEDA" settle > /dev/null
expect_active 3 "a vertical wheel notch"
pointer notch-horizontal -1
"$ANDROMEDA" settle > /dev/null
expect_active 2 "a horizontal wheel notch"
echo "finger travel and wheel notches drive the Deck's cards"
