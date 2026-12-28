#!/usr/bin/env bash
# A settled Grid draws nothing, with and without an enlarged desktop. Closing the overview, changing its style and taking
# the desktop away while it is enlarged leave no enlarged or dimmed desktop behind.
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"

cat >> "$ANDROMEDA_CONFIG" <<'EOF2'

[output."HEADLESS-1"]
workspaces = 20

[overview]
style = "grid"
background_blur = false

[animation]
enabled = false
EOF2
"$ANDROMEDA" msg config-reload > /dev/null
"$ANDROMEDA" settle > /dev/null

readonly RED='r > 0.7 && g < 0.4 && b < 0.4'
readonly SHOT="$ANDROMEDA_RUNTIME_DIR/grid-idle.png"
move() { "$ANDROMEDA_POINTER_CLIENT" 1280 720 move "$1" "$2"; }
probe() { grim -o HEADLESS-1 "$SHOT"; "$ANDROMEDA_PIXEL_PROBE" "$SHOT" "$@"; }
more() { (($(probe count "$RED") > $1)); }
same() { local now; now=$(probe count "$RED"); ((now > $1 - 50 && now < $1 + 50)); }
expect() { await_until 60 0.05 "${@:2}" || { echo "$1: $(probe count "$RED") red pixels, wanted $2 $3"; exit 1; }; }
commits() { "$ANDROMEDA" output-commits --json | jq -r '."HEADLESS-1" // .ok."HEADLESS-1"'; }
# Every style draws one late frame about 2 s after the overview opens, so one of two stretches may hold it.
quiet() {
  local before after
  "$ANDROMEDA" settle > /dev/null
  for _ in 1 2; do
    before=$(commits)
    sleep 2 # real time: a settled overview must stay silent for this long
    after=$(commits)
    ((after == before)) && return 0
  done
  echo "$1 kept drawing: $((after - before)) commits in 2 s"
  exit 1
}
open() { "$ANDROMEDA" msg overview-open > /dev/null; "$ANDROMEDA" settle > /dev/null; }

FILL_COLOR=0xFFE04040 "$ANDROMEDA_UNMAP_CLIENT" idle-a 900 500 > /dev/null 2>&1 &
await_count 1
"$ANDROMEDA" msg workspace-switch:3 > /dev/null
move 2 2
open
tile=$(probe count "$RED")
read -r x y w h < <(probe bbox "$RED")
((w > 0)) || { echo "desktop 1 is not in a grid of 20"; exit 1; }
at_x=$((x + w / 2)) at_y=$((y + h / 2))
quiet "a settled grid of 20 desktops"

enlarge() { move "$at_x" "$at_y"; expect "desktop 1 did not enlarge" more $((tile * 3 / 2)); }
enlarge
quiet "a grid with an enlarged desktop"

"$ANDROMEDA" msg overview-close > /dev/null
"$ANDROMEDA" settle > /dev/null
move 2 2
open
expect "the grid came back with an enlarged desktop" same "$tile"

enlarge
sed -i 's/^style = "grid"/style = "strip"/' "$ANDROMEDA_CONFIG"
"$ANDROMEDA" msg config-reload > /dev/null
open
move 2 2
sed -i 's/^style = "strip"/style = "grid"/' "$ANDROMEDA_CONFIG"
"$ANDROMEDA" msg config-reload > /dev/null
open
expect "the grid came back from another style with an enlarged desktop" same "$tile"

# The last desktop's tile sits in the last row; it goes away while it is enlarged.
"$ANDROMEDA" msg overview-close > /dev/null
"$ANDROMEDA" msg workspace-switch:20 > /dev/null
FILL_COLOR=0xFF40E040 "$ANDROMEDA_UNMAP_CLIENT" idle-b 900 500 > /dev/null 2>&1 &
last=$!
await_count 2
"$ANDROMEDA" msg workspace-switch:3 > /dev/null
open
read -r x y w h < <(probe bbox 'r < 0.4 && g > 0.7 && b < 0.4')
((w > 0)) || { echo "desktop 20 is not in the grid"; exit 1; }
move $((x + w / 2)) $((y + h / 2))
undimmed() { (($(probe count "$RED") >= 50)); }
dimmed() { ! undimmed; }
expect "desktop 20 did not enlarge" dimmed ""
kill "$last"
await_count 1
sed -i 's/^workspaces = 20/workspaces = 4/' "$ANDROMEDA_CONFIG"
"$ANDROMEDA" msg config-reload > /dev/null
move 2 2
open
expect "the other desktops stayed dim after the enlarged one went" undimmed ""
quiet "the grid after its enlarged desktop went"
echo "the grid settles silently and gives every enlarged desktop back"
