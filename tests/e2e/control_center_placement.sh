#!/usr/bin/env bash
# An empty-space right click on a top bar opens Control Center at the click (Open near click on). A reserved left bar
# must not shove a panel near the right end through the right edge: its surface stays inside the output.
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/control-center-placement}
source "$(dirname "$0")/lib.sh"
export POINTER=$ROOT/compositor/build-debug/tests/pointer-client
boot_headless 1

cat >> "$RUNTIME/home/.config/andromeda/shell/config.toml" <<'TOML'

[shell.panel]
control_center_placement = "attached"
control_center_position = "auto"
open_near_click_control_center = true

[bar.main]
position = "top"
thickness = 40
margin_ends = 0
margin_edge = 0
shadow = false
islands = false
start = []
center = []
end = ["control-center"]

[bar.main.dead_zone]
click_through = false

[bar.main.dead_zone.actions]
right = "panel-toggle control-center quick"

[bar.left_test]
position = "left"
thickness = 64
margin_ends = 0
margin_edge = 0
reserve_space = true
shadow = false
islands = false
start = ["clock"]
center = []
end = []
TOML

with_noctalia '
  fail() { echo "FAIL: $*" >&2; exit 1; }
  panel() {
    "$ANDROMEDA" layers --json | jq -ce "[.[] | select(.namespace == \"andromeda-attached-panel\" and .mapped)][0] // empty"
  }
  reserve_left() {
    "$ANDROMEDA" layers --json | jq -e "any(.[]; .namespace == \"andromeda-bar-left_test\" and .mapped and .exclusive_zone > 0)" >/dev/null
  }
  panel_open() { panel >/dev/null; }
  panel_closed() { ! panel_open; }
  open_at() {
    "$POINTER" 1280 720 move "$1" "$click_y" click 273 >/dev/null
    wait_for "right-click at x=$1 did not open Control Center" panel_open
    panel
    "$NOCTALIA" msg panel-close control-center >/dev/null
    wait_for "Control Center did not close" panel_closed
  }
  wait_for "the test left bar did not reserve space" reserve_left
  click_y=$("$ANDROMEDA" layers --json | jq -er "[.[] | select(.namespace == \"andromeda-bar-main\" and .mapped)][0] | .y + (.h / 2 | floor)")
  middle=$(open_at 700)
  edge=$(open_at 1150) # the empty bar left of the Control Center button, which ends the bar
  [[ $(jq -r ".x" <<< "$middle") != $(jq -r ".x" <<< "$edge") ]] ||
    fail "Control Center ignored Open near click: two click positions gave the same x"
  overhang=$(jq -r ".x + .w - 1280" <<< "$edge")
  ((overhang <= 0)) || fail "the left reservation pushed Control Center $overhang px past the right edge: $edge"
'
echo "PASS: right clicks open Control Center near the click, inside the right edge with a left reservation"
