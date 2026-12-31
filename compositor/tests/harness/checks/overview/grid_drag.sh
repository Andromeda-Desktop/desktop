#!/usr/bin/env bash
# The enlarged Grid desktop owns the pointer wherever it is drawn, also over a neighbour's slot: pointing at its window
# there keeps it enlarged instead of enlarging the neighbour, a drag from there lifts the window, and a drop on another
# tile moves the window to that desktop with the overview still open. A click there enters the enlarged desktop, not
# the one under it.
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"

cat >> "$ANDROMEDA_CONFIG" << 'EOF2'

[output."HEADLESS-1"]
workspaces = 6

[overview]
style = "grid"
background_blur = false

[animation]
enabled = false

[layout]
mode = "dwindle"
EOF2
"$ANDROMEDA" msg config-reload > /dev/null
"$ANDROMEDA" settle > /dev/null

readonly BTN_LEFT=272
readonly W=1280 H=720
readonly RED='r > 0.7 && g < 0.4 && b < 0.4'
readonly BLUE='r < 0.4 && g < 0.4 && b > 0.7'
readonly GREEN='r < 0.4 && g > 0.7 && b < 0.4'
readonly SHOT="$ANDROMEDA_RUNTIME_DIR/grid-drag.png"
active() { "$ANDROMEDA" workspaces --json | jq -r '.[] | select(.output == "HEADLESS-1" and .active) | .index'; }
index_of_window() {
  local id
  id=$("$ANDROMEDA" windows --json | jq -r --arg t "$1" '.[] | select(.title == $t) | .workspace')
  "$ANDROMEDA" workspaces --json | jq -r --arg id "$id" '.[] | select(.id == $id) | .index'
}
move() { "$ANDROMEDA_POINTER_CLIENT" "$W" "$H" move "$1" "$2"; }
probe() { grim -o HEADLESS-1 "$SHOT"; "$ANDROMEDA_PIXEL_PROBE" "$SHOT" "$@"; }
more() { (($(probe count "$1") > $2)); }
expect() { await_until 60 0.05 "$@" || { echo "${label:?}: $(probe count "$2") pixels, expected $1 than $3"; exit 1; }; }
expect_active() { [[ $(active) == "$1" ]] || { echo "$2: desktop $(active) is active, expected $1"; exit 1; }; }

FILL_COLOR=0xFFE04040 "$ANDROMEDA_UNMAP_CLIENT" grid-red 620 680 > /dev/null 2>&1 &
await_count 1
FILL_COLOR=0xFF4040E0 "$ANDROMEDA_UNMAP_CLIENT" grid-blue 620 680 > /dev/null 2>&1 &
await_count 2
"$ANDROMEDA" msg workspace-switch:3 > /dev/null
FILL_COLOR=0xFF40E040 "$ANDROMEDA_UNMAP_CLIENT" grid-green 900 500 > /dev/null 2>&1 &
await_count 3
"$ANDROMEDA" msg workspace-switch:5 > /dev/null
move 2 2
"$ANDROMEDA" settle > /dev/null
"$ANDROMEDA" msg overview-open > /dev/null
"$ANDROMEDA" settle > /dev/null

read -r x y w h < <(probe bbox "$GREEN")
((w > 0)) || { echo "desktop 3 is not in the grid"; exit 1; }
green_x=$((x + w / 2)) green_y=$((y + h / 2))
read -r x y w h < <(probe bbox "$RED")
((w > 0)) || { echo "desktop 1 is not in the grid"; exit 1; }
red=$(probe count "$RED")

move $((x + w / 2)) $((y + h / 2))
label="pointing at desktop 1 did not enlarge it" expect more "$RED" $((red * 3 / 2))

# The right window of the enlarged desktop reaches over the slot of desktop 2, beside it.
read -r x y w h < <(probe bbox "$BLUE")
((w > 0)) || { echo "the blue window is not in the enlarged desktop"; exit 1; }
blue_x=$((x + w * 3 / 4)) blue_y=$((y + h / 2))
move "$blue_x" "$blue_y"
"$ANDROMEDA" settle > /dev/null
sleep 0.3 # real time: the dwell timer that would enlarge another desktop runs on the wall clock
"$ANDROMEDA" settle > /dev/null
more "$RED" $((red * 3 / 2)) || { echo "pointing at a window of the enlarged desktop enlarged another desktop"; exit 1; }

pointer_hold "$W" "$H" move "$blue_x" "$blue_y" press "$BTN_LEFT" move "$blue_x" $((blue_y - 4)) \
  move "$blue_x" $((blue_y - 9)) move "$blue_x" $((blue_y - 16)) \
  -- move "$green_x" $((green_y + 6)) move "$green_x" "$green_y" mark over hold release "$BTN_LEFT"
"$ANDROMEDA" settle > /dev/null
pointer_step over
"$ANDROMEDA" settle > /dev/null
pointer_release
"$ANDROMEDA" settle > /dev/null

expect_active 5 "a window dropped on another desktop's tile"
await_until 60 0.05 test "$(index_of_window grid-blue)" = 3 ||
  { echo "the dragged window is on desktop $(index_of_window grid-blue), expected 3"; exit 1; }
[[ $(index_of_window grid-red) == 1 ]] || { echo "the red window left desktop 1"; exit 1; }

# Alone, the red window fills desktop 1, so enlarged its right edge lies over the slot of desktop 2 as well.
move 2 2
"$ANDROMEDA" settle > /dev/null
read -r x y w h < <(probe bbox "$RED")
red=$(probe count "$RED")
move $((x + w / 2)) $((y + h / 2))
label="pointing at desktop 1 again did not enlarge it" expect more "$RED" $((red * 3 / 2))
read -r x y w h < <(probe bbox "$RED")
"$ANDROMEDA_POINTER_CLIENT" "$W" "$H" move $((x + w * 9 / 10)) $((y + h / 2)) click "$BTN_LEFT"
"$ANDROMEDA" settle > /dev/null
expect_active 1 "a click on the enlarged desktop where it covers a neighbour"
echo "the enlarged grid desktop keeps the pointer over its neighbours, and its windows drag to another tile"
