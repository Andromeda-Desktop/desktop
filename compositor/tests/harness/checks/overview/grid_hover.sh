#!/usr/bin/env bash
# The Grid shows every desktop as a tile. Pointing at one enlarges it and dims the others, moving to the next one changes
# places, leaving shrinks it, and a click enters the desktop under the pointer. The arrows walk the tiles, Enter enters.
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"

cat >> "$ANDROMEDA_CONFIG" <<'EOF2'

[output."HEADLESS-1"]
workspaces = 6

[overview]
style = "grid"
background_blur = false

[animation]
enabled = false
EOF2
"$ANDROMEDA" msg config-reload > /dev/null
"$ANDROMEDA" settle > /dev/null

readonly K_1=2 K_2=3 K_ESC=1 K_F2=60 K_ENTER=28 K_LEFT=105 K_RIGHT=106
readonly RED='r > 0.7 && g < 0.4 && b < 0.4'
readonly BLUE='r < 0.4 && g < 0.4 && b > 0.7'
readonly DIM_BLUE='r < 0.3 && g < 0.3 && b > 0.35 && b < 0.7'
readonly SHOT="$ANDROMEDA_RUNTIME_DIR/grid-hover.png"
active() { "$ANDROMEDA" workspaces --json | jq -r '.[] | select(.output == "HEADLESS-1" and .active) | .index'; }
move() { "$ANDROMEDA_POINTER_CLIENT" 1280 720 move "$1" "$2"; }
key() { "$ANDROMEDA_POINTER_CLIENT" 1280 720 tap "$1"; "$ANDROMEDA" settle > /dev/null; }
probe() { grim -o HEADLESS-1 "$SHOT"; "$ANDROMEDA_PIXEL_PROBE" "$SHOT" "$@"; }
# more COLOUR N / fewer COLOUR N: how many pixels of the screen have the colour.
more() { (($(probe count "$1") > $2)); }
fewer() { (($(probe count "$1") < $2)); }
expect() { await_until 60 0.05 "$@" || { echo "${label:?}: $(probe count "$2") pixels, expected $1 than $3"; exit 1; }; }
expect_active() { [[ $(active) == "$1" ]] || { echo "$2: desktop $(active) is active, expected $1"; exit 1; }; }

FILL_COLOR=0xFFE04040 "$ANDROMEDA_UNMAP_CLIENT" grid-a 900 500 > /dev/null 2>&1 &
await_count 1
"$ANDROMEDA" msg workspace-switch:2 > /dev/null
FILL_COLOR=0xFF4040E0 "$ANDROMEDA_UNMAP_CLIENT" grid-b 900 500 > /dev/null 2>&1 &
await_count 2
"$ANDROMEDA" msg workspace-switch:4 > /dev/null
move 2 2
"$ANDROMEDA" settle > /dev/null
"$ANDROMEDA" msg overview-open > /dev/null
"$ANDROMEDA" settle > /dev/null

read -r x y w h < <(probe bbox "$RED")
((w > 0)) || { echo "desktop 1 is not in the grid"; exit 1; }
red_x=$((x + w / 2)) red_y=$((y + h / 2))
read -r x y w h < <(probe bbox "$BLUE")
((w > 0)) || { echo "desktop 2 is not in the grid"; exit 1; }
blue_x=$((x + w / 2)) blue_y=$((y + h / 2))
red=$(probe count "$RED")
blue=$(probe count "$BLUE")

move "$red_x" "$red_y"
label="pointing at desktop 1 did not enlarge it" expect more "$RED" $((red * 3 / 2))
label="the other desktops did not dim" expect fewer "$BLUE" 50
expect_active 4 "pointing at a desktop"

# The enlarged desktop keeps the pointer over its whole rect, which may cover the neighbour's slot: leaving it first
# hands the grid back to the slots (grid_drag.sh checks that it keeps it).
move 2 2
label="desktop 1 stayed enlarged after the pointer left" expect fewer "$RED" $((red + 50))
move "$blue_x" "$blue_y"
label="pointing at desktop 2 did not enlarge it" expect more "$BLUE" $((blue * 3 / 2))
label="desktop 1 stayed enlarged" expect fewer "$RED" 50

move 2 2
label="desktop 2 stayed enlarged after the pointer left" expect fewer "$BLUE" $((blue + 50))
label="the desktops stayed dim after the pointer left" expect more "$RED" $((red - 50))
label="the desktops stayed dim after the pointer left" expect fewer "$DIM_BLUE" 50

move "$red_x" "$red_y"
label="pointing at desktop 1 again did not enlarge it" expect more "$RED" $((red * 3 / 2))
"$ANDROMEDA_POINTER_CLIENT" 1280 720 move "$red_x" "$red_y" click 272
"$ANDROMEDA" settle > /dev/null
expect_active 1 "a click on the enlarged desktop"
label="the overview stayed open after the click" expect more "$RED" 100000

move 2 2
"$ANDROMEDA" msg overview-open > /dev/null
"$ANDROMEDA" settle > /dev/null
key "$K_LEFT"
expect_active 1 "Left on the first desktop"
key "$K_RIGHT"
expect_active 2 "Right"
label="Right did not show the next desktop enlarged" expect more "$BLUE" $((blue * 3 / 2))
key "$K_1"
expect_active 1 "the digit 1"
label="the digit 1 did not show desktop 1 enlarged" expect more "$RED" $((red * 3 / 2))
label="desktop 2 stayed enlarged after the digit 1" expect fewer "$BLUE" 50
# The name being typed is that of desktop 1: an enlarged neighbour would hide it. The pointer leaves desktop 1, enlarged
# by its digit, before it goes to the neighbour, as above.
move "$red_x" "$red_y"
move 2 2
label="desktop 1 stayed enlarged after the pointer left it again" expect fewer "$RED" $((red + 50))
move "$blue_x" "$blue_y"
label="pointing at desktop 2 did not enlarge it before the rename" expect more "$BLUE" $((blue * 3 / 2))
key "$K_F2"
label="desktop 2 stayed enlarged over the rename" expect fewer "$BLUE" $((blue + 50))
label="the desktops stayed dim during the rename" expect more "$RED" $((red - 50))
key "$K_ESC"
key "$K_2"
expect_active 2 "the digit 2"
key "$K_ENTER"
label="Enter did not enter the desktop" expect more "$BLUE" 100000
echo "the grid enlarges the desktop under the pointer or the arrows, and a click or Enter enters it"
