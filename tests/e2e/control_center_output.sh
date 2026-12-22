#!/usr/bin/env bash
# One Control Center on two outputs. Use real bar actions; a socket command has no originating output.
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/control-center-output}
source "$(dirname "$0")/lib.sh"
export POINTER=$ROOT/compositor/build-debug/tests/pointer-client
boot_headless 2

cat >> "$RUNTIME/home/.config/andromeda/shell/config.toml" <<'TOML'

[shell.panel]
control_center_placement = "attached"
control_center_position = "auto"
open_near_click_control_center = true

[bar.main]
position = "top"
thickness = 40
padding = 6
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
right = "panel-toggle control-center"
left = "panel-open control-center detail-sound"
middle = "panel-toggle control-center quick"
TOML

with_noctalia '
  layers() { "$ANDROMEDA" layers --json; }
  bars() { layers | jq -c "[.[] | select(.namespace == \"andromeda-bar-main\" and .mapped)] | sort_by(.x)"; }
  ready() { bars | jq -e "length == 2 and .[0].x < .[1].x" >/dev/null; }
  fail() { echo "FAIL: $*" >&2; layers; "$NOCTALIA" msg panel-state; exit 1; }
  wait_for "expected two bars" ready
  bars > "$OUT/bars.json"
  click() {
    local x y
    read -r x y < <(jq -r ".[$1] | [.x + $2, .y + (.h / 2 | floor)] | @tsv" "$OUT/bars.json")
    "$POINTER" 2560 720 move "$x" "$y" click "$3" >/dev/null
  }
  shown() {
    [[ $("$NOCTALIA" msg panel-state) == "control-center $2" ]] &&
      layers | jq -e --arg target "$1" "[.[] | select((.namespace == \"andromeda-attached-panel\" or .namespace == \"andromeda-panel\") and .mapped) | .output] == [\$target]" >/dev/null
  }
  expect() {
    local output
    output=$(jq -r ".[$1].output" "$OUT/bars.json")
    wait_for "expected one $2 sheet on $output" shown "$output" "$2"
    settle_shell
    shown "$output" "$2" || fail "unstable $2 sheet on $output"
    echo "PASS: one $2 sheet on $output"
  }
  closed() { [[ $("$NOCTALIA" msg panel-state) == none ]]; }

  click 0 600 272
  expect 0 detail-sound
  "$POINTER" 2560 720 move 1990 20 >/dev/null
  "$NOCTALIA" msg panel-open control-center >/dev/null
  expect 0 detail-sound
  click 1 710 273
  expect 1 detail-sound
  click 0 700 274
  expect 0 quick
  click 1 600 272
  expect 1 detail-sound
  click 1 600 273
  wait_for "same-output toggle did not close" closed

  # The single widget at the trailing edge opens Quick, not an empty-space action.
  click 0 1258 272
  expect 0 quick
  click 1 1258 272
  expect 1 quick
  click 1 1258 272
  wait_for "same widget did not close" closed
'
echo "PASS: Control Center follows the triggering bar and toggles locally"
