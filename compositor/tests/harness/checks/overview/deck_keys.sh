#!/usr/bin/env bash
# Deck keys: Left and Right glide the cards one desktop at a time and keep the overview open, Enter enters the desktop
# in the centre, and Up and Down do not step desktops.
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

readonly K_ENTER=28 K_UP=103 K_LEFT=105 K_RIGHT=106 K_DOWN=108
readonly RED='r > 0.7 && g < 0.4 && b < 0.4'
readonly GREEN='r < 0.4 && g > 0.7 && b < 0.4'
readonly BLUE='r < 0.4 && g < 0.4 && b > 0.7'
readonly SHOT="$ANDROMEDA_RUNTIME_DIR/deck-keys.png"
active() { "$ANDROMEDA" workspaces --json | jq -r '.[] | select(.output == "HEADLESS-1" and .active) | .index'; }
key() { "$ANDROMEDA_POINTER_CLIENT" 1280 720 tap "$1"; "$ANDROMEDA" settle > /dev/null; }
count() {
  grim -o HEADLESS-1 "$SHOT"
  "$ANDROMEDA_PIXEL_PROBE" "$SHOT" count "$1" "$2"
}
expect_active() {
  [[ $(active) == "$1" ]] || { echo "$2: desktop $(active) is active, expected $1"; exit 1; }
}

FILL_COLOR=0xFFE04040 "$ANDROMEDA_UNMAP_CLIENT" keys-a 700 450 > /dev/null 2>&1 &
await_count 1
"$ANDROMEDA" msg workspace-switch:2 > /dev/null
FILL_COLOR=0xFF40E040 "$ANDROMEDA_UNMAP_CLIENT" keys-b 700 450 > /dev/null 2>&1 &
await_count 2
"$ANDROMEDA" msg workspace-switch:3 > /dev/null
FILL_COLOR=0xFF4040E0 "$ANDROMEDA_UNMAP_CLIENT" keys-c 700 450 > /dev/null 2>&1 &
await_count 3
"$ANDROMEDA" msg workspace-switch:2 > /dev/null
"$ANDROMEDA" settle > /dev/null
"$ANDROMEDA" msg overview-open > /dev/null
"$ANDROMEDA" settle > /dev/null

key $K_RIGHT
expect_active 3 "Right"
blue=$(count "$BLUE" '200x100+540+310')
((blue >= 15000)) || { echo "Right did not glide desktop 3 to the centre with the overview up: $blue blue pixels"; exit 1; }
key $K_DOWN
key $K_UP
expect_active 3 "Up and Down"
key $K_LEFT
key $K_LEFT
expect_active 1 "Left twice"
red=$(count "$RED" '200x100+540+310')
((red >= 15000)) || { echo "Left did not glide desktop 1 to the centre with the overview up: $red red pixels"; exit 1; }
key $K_RIGHT
key $K_ENTER
expect_active 2 "Enter"
green=$(count "$GREEN" '1280x720+0+0')
((green >= 250000)) || { echo "Enter did not enter desktop 2 at full size: $green green pixels"; exit 1; }
echo "Left and Right glide the Deck, Enter enters the centre desktop"
