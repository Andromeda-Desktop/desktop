#!/usr/bin/env bash
# Empty-space right clicks on a top bar should land at the same status-side
# position. A reserved left bar must not shove that panel through the right edge.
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
    "$ANDROMEDA" layers --json | jq -ce "[.[] | select(.namespace == \"noctalia-attached-panel\" and .mapped)][0] // empty"
  }
  reserve_left() {
    "$ANDROMEDA" layers --json | jq -e "any(.[]; .namespace == \"noctalia-bar-left_test\" and .mapped and .exclusive_zone > 0)" >/dev/null
  }
  panel_open() { panel >/dev/null; }
  panel_closed() { ! panel_open; }
  wait_for "the test left bar did not reserve space" reserve_left
  click_y=$("$ANDROMEDA" layers --json | jq -er "[.[] | select(.namespace == \"noctalia-bar-main\" and .mapped)][0] | .y + (.h / 2 | floor)")
  "$POINTER" 1280 720 move 320 "$click_y" click 273 >/dev/null
  wait_for "right-click did not open Control Center" panel_open
  first=$(panel)
  jq -e "(.anchor | index(\"right\")) != null and .x > 640" <<< "$first" > /dev/null ||
    fail "Control Center did not open by the status-side edge"
  "$NOCTALIA" msg panel-close control-center >/dev/null
  wait_for "Control Center did not close" panel_closed
  "$POINTER" 1280 720 move 696 "$click_y" click 273 >/dev/null
  wait_for "second right-click did not open Control Center" panel_open
  second=$(panel)
  [[ $(jq -r ".x" <<< "$first") == $(jq -r ".x" <<< "$second") ]] ||
    fail "clicking a different empty bar location moved the panel"
'
echo "PASS: right clicks open Control Center at the same status-side position"
