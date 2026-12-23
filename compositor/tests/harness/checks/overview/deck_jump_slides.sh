#!/usr/bin/env bash
# A multi-row move in the Deck keeps every card in view where it is and slides it off with the glide; the destination
# enters from beyond the far edge instead of replacing the card beside the centre at once.
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"

cat >> "$ANDROMEDA_CONFIG" <<'EOF'

[layout]
mode = "floating"

[output."HEADLESS-1"]
workspaces = 12

[overview]
style = "deck"
background_blur = false

[animation]
enabled = true
EOF
"$ANDROMEDA" msg config-reload > /dev/null
"$ANDROMEDA" settle > /dev/null

readonly RED='r > 0.7 && g < 0.4 && b < 0.4'
readonly GREEN='r < 0.4 && g > 0.7 && b < 0.4'
readonly BLUE='r < 0.4 && g < 0.4 && b > 0.7'
FILL_COLOR=0xFFE04040 "$ANDROMEDA_UNMAP_CLIENT" deck-first 700 450 > /dev/null 2>&1 &
await_count 1
"$ANDROMEDA" msg workspace-switch:2 > /dev/null
FILL_COLOR=0xFF40E040 "$ANDROMEDA_UNMAP_CLIENT" deck-second 700 450 > /dev/null 2>&1 &
await_count 2
"$ANDROMEDA" msg workspace-switch:11 > /dev/null
FILL_COLOR=0xFF4040E0 "$ANDROMEDA_UNMAP_CLIENT" deck-last 700 450 > /dev/null 2>&1 &
await_count 3
"$ANDROMEDA" msg workspace-switch:1 > /dev/null
"$ANDROMEDA" settle > /dev/null
"$ANDROMEDA" msg overview-open > /dev/null
"$ANDROMEDA" settle > /dev/null

readonly SHOT="$ANDROMEDA_RUNTIME_DIR/deck-jump.png"
count() { "$ANDROMEDA_PIXEL_PROBE" "$SHOT" count "$1"; }

"$ANDROMEDA" clock-freeze > /dev/null
grim -o HEADLESS-1 "$SHOT"
"$ANDROMEDA" msg workspace-switch:11 > /dev/null
grim -o HEADLESS-1 "$SHOT"
"$ANDROMEDA" clock-advance 30 > /dev/null
grim -o HEADLESS-1 "$SHOT"
red=$(count "$RED")
green=$(count "$GREEN")
blue=$(count "$BLUE")
((red >= 2000)) || { echo "the first desktop's card left the view at once: $red red pixels"; exit 1; }
((green >= 1000)) || { echo "the card beside the centre was replaced at once by the destination: $green green pixels"; exit 1; }
((blue <= 50)) || { echo "the destination appeared before it slid in from the far edge: $blue blue pixels"; exit 1; }

"$ANDROMEDA" clock-resume > /dev/null
"$ANDROMEDA" settle > /dev/null
grim -o HEADLESS-1 "$SHOT"
centre=$("$ANDROMEDA_PIXEL_PROBE" "$SHOT" count "$BLUE" '200x100+540+310')
((centre >= 15000)) || { echo "the destination did not arrive in the centre: $centre of 20000 pixels"; exit 1; }
echo "a multi-row move slides the cards in view off and the destination in"
