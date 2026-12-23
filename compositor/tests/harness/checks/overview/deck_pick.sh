#!/usr/bin/env bash
# A click in the Deck lands on the card drawn under it: the empty corner of a slanted card's bounding box hits nothing, a
# side card (on its desktop or on one of its windows) glides to the centre and keeps the overview open, and a window on
# the centre card enters its desktop with that window focused.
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

readonly RED='r > 0.7 && g < 0.4 && b < 0.4'
readonly BLUE='r < 0.4 && g < 0.4 && b > 0.7'
readonly SHOT="$ANDROMEDA_RUNTIME_DIR/deck-pick.png"
active() { "$ANDROMEDA" workspaces --json | jq -r '.[] | select(.output == "HEADLESS-1" and .active) | .index'; }
click() { "$ANDROMEDA_POINTER_CLIENT" 1280 720 move "$1" "$2" click 272; "$ANDROMEDA" settle > /dev/null; }
centre_count() {
  grim -o HEADLESS-1 "$SHOT"
  "$ANDROMEDA_PIXEL_PROBE" "$SHOT" count "$1" '150x100+470+330'
}
screen_count() {
  grim -o HEADLESS-1 "$SHOT"
  "$ANDROMEDA_PIXEL_PROBE" "$SHOT" count "$1"
}
expect_active() {
  [[ $(active) == "$1" ]] || { echo "$2: desktop $(active) is active, expected $1"; exit 1; }
}

FILL_COLOR=0xFFE04040 "$ANDROMEDA_UNMAP_CLIENT" pick-a 500 400 > /dev/null 2>&1 &
await_count 1
FILL_COLOR=0xFF40E040 "$ANDROMEDA_UNMAP_CLIENT" pick-b 500 400 > /dev/null 2>&1 &
await_count 2
"$ANDROMEDA" msg workspace-switch:3 > /dev/null
FILL_COLOR=0xFF4040E0 "$ANDROMEDA_UNMAP_CLIENT" pick-c 500 400 > /dev/null 2>&1 &
await_count 3
"$ANDROMEDA" msg workspace-switch:2 > /dev/null
"$ANDROMEDA" settle > /dev/null
"$ANDROMEDA" msg overview-open > /dev/null
"$ANDROMEDA" settle > /dev/null

# The top-right corner of desktop 1's bounding box is outside the slanted card.
click 356 237
expect_active 2 "a click in the empty corner beside a slanted card"

# Pressing desktop 1's card, then the cards that follow it, glides each to the centre and keeps the overview up.
click 38 384
expect_active 1 "a click on the left card"
red=$(screen_count "$RED")
((red <= 60000)) || { echo "the overview closed on a click on a side card: $red red pixels on the screen"; exit 1; }
red=$(centre_count "$RED")
((red >= 12000)) || { echo "the left card did not glide to the centre: $red red pixels"; exit 1; }
click 1065 365
expect_active 2 "a click on the right card"
click 1065 365
expect_active 3 "a second click on the next right card"
blue=$(screen_count "$BLUE")
((blue <= 60000)) || { echo "the overview closed on a click on a side card: $blue blue pixels on the screen"; exit 1; }
blue=$(centre_count "$BLUE")
((blue >= 5000)) || { echo "the right card did not glide to the centre: $blue blue pixels"; exit 1; }

# Back on desktop 1, the window under the pointer on the centre card is entered, not the desktop's focused one.
click 38 384
click 38 384
expect_active 1 "going back to the first desktop"
click 544 361
expect_active 1 "a click on a window of the centre card"
focused=$("$ANDROMEDA" windows --json | jq -r '[.[] | select(.focused and .workspace == "HEADLESS-1:1") | .title] | if length == 1 then .[0] else "none" end')
[[ $focused == pick-a ]] || { echo "a click on the centre card's left window focused $focused"; exit 1; }
grim -o HEADLESS-1 "$SHOT"
overlay=$("$ANDROMEDA_PIXEL_PROBE" "$SHOT" count "$RED" '1280x720+0+0')
((overlay >= 100000)) || { echo "the overview stayed up after the click on the centre card: $overlay red pixels"; exit 1; }
echo "clicks land on the card drawn under the pointer"
