#!/usr/bin/env bash
# A four-finger swipe that starts while the overview row slides to another desktop, and returns to open, leaves the row
# at rest on that desktop, not between two.
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"

readonly BLUE='b > 0.6 && r < 0.1 && g < 0.1'
readonly IMAGE="$ANDROMEDA_RUNTIME_DIR/row.png"

cat >> "$ANDROMEDA_CONFIG" <<'CONFIG'
[overview]
style = "strip"
zoom = 0.5
background_blur = false
[output."HEADLESS-1"]
workspace_axis = "vertical"
CONFIG
"$ANDROMEDA" msg config-reload > /dev/null

swipe() { "$ANDROMEDA" swipe-test "$@" --json > /dev/null; }
wait_title() {
  for _ in $(seq 80); do
    [[ -n $("$ANDROMEDA" windows --json | jq -r --arg t "$1" '.[] | select(.title == $t) | .id') ]] && return 0
    sleep 0.025
  done
  echo "$1 never mapped"
  exit 1
}
blue_box() {
  grim -l 0 -o HEADLESS-1 "$IMAGE"
  "$ANDROMEDA_PIXEL_PROBE" "$IMAGE" bbox "$BLUE"
}

FILL_COLOR=0xFFFF0000 "$ANDROMEDA_UNMAP_CLIENT" red 1200 700 > /dev/null 2>&1 &
wait_title red
"$ANDROMEDA" msg workspace-switch:2 > /dev/null
FILL_COLOR=0xFF0000FF "$ANDROMEDA_UNMAP_CLIENT" blue 1200 700 > /dev/null 2>&1 &
wait_title blue
"$ANDROMEDA_POINTER_CLIENT" 1280 720 move 5 5
"$ANDROMEDA" msg overview-open > /dev/null
"$ANDROMEDA" settle > /dev/null
resting=$(blue_box)

"$ANDROMEDA" msg workspace-switch:1 > /dev/null
"$ANDROMEDA" settle > /dev/null
[[ $(blue_box) != "$resting" ]] || { echo "the row did not move to desktop 1"; exit 1; }

"$ANDROMEDA" clock-freeze > /dev/null
"$ANDROMEDA" msg workspace-switch:2 > /dev/null
"$ANDROMEDA" clock-advance 16 > /dev/null
"$ANDROMEDA" clock-advance 48 > /dev/null
[[ $(blue_box) != "$resting" ]] || { echo "the row landed before the swipe"; exit 1; }
swipe begin 1000 4
for t in 1016 1032 1048; do swipe update "$t" 0 10; done
"$ANDROMEDA" clock-advance 16 > /dev/null
for t in 1100 1200 1300; do swipe update "$t" 0 -10; done
swipe end 1600 0
"$ANDROMEDA" clock-advance 3000 > /dev/null
"$ANDROMEDA" clock-resume > /dev/null
"$ANDROMEDA" settle > /dev/null
after=$(blue_box)
[[ $after == "$resting" ]] || { echo "the row rests between two desktops: $after, expected $resting"; exit 1; }
echo "a swipe over a sliding overview row lets the row reach its desktop"
