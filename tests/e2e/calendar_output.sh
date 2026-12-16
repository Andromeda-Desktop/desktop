#!/usr/bin/env bash
# Move the clock's month sheet between two outputs without closing or forgetting its browsed month.
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/calendar-output}
source "$(dirname "$0")/lib.sh"
export POINTER=$ROOT/compositor/build-debug/tests/pointer-client
export LC_ALL=C TZ=UTC
boot_headless 2

cat >> "$RUNTIME/home/.config/andromeda/shell/config.toml" <<'TOML'

[bar.main]
position = "top"
thickness = 40
padding = 6
margin_ends = 0
margin_edge = 0
shadow = false
islands = false
start = []
center = ["clock"]
end = []

# On this head the clock must genuinely anchor at the edge, not reuse center geometry from the other head.
[bar.main.monitor.HEADLESS-1]
center = []
end = ["clock"]
TOML

with_noctalia '
  layers() { "$ANDROMEDA" layers --json; }
  fail() { echo "FAIL: $*" >&2; layers; exit 1; }
  bars() { layers | jq -c "[.[] | select(.namespace == \"noctalia-bar-main\" and .mapped)]"; }
  bars_ready() { bars | jq -e "length == 2 and ([.[].output] | sort) == [\"HEADLESS-1\", \"HEADLESS-2\"]" >/dev/null; }
  wait_for "missing clock bars" bars_ready
  bars > "$OUT/bars.json"
  click_clock() {
    local x y
    read -r x y < <(jq -r --arg output "$1" --argjson offset "$2" ".[] | select(.output == \$output) | [.x + \$offset, .y + (.h / 2 | floor)] | @tsv" "$OUT/bars.json")
    "$POINTER" 2560 720 move "$x" "$y" click 272 >/dev/null
  }
  panels() {
    layers | jq -c "[.[] | select((.namespace == \"noctalia-panel\" or .namespace == \"noctalia-attached-panel\") and .mapped)]"
  }
  on_output() { panels | jq -e --arg target "$1" "map(.output) == [\$target]" >/dev/null; }
  no_panel() { panels | jq -e "length == 0" >/dev/null; }
  expect() {
    wait_for "expected only one calendar on $1" on_output "$1"
    settle_shell
    on_output "$1" || fail "unstable calendar on $1"
    panels > "$OUT/$2.json"
    local origin
    origin=$(jq -r --arg output "$1" ".[] | select(.output == \$output) | .x" "$OUT/bars.json")
    jq -e --argjson origin "$origin" --argjson min "$3" --argjson max "$4" \
      ".[0] | .x - \$origin >= \$min and .x - \$origin <= \$max" "$OUT/$2.json" > /dev/null \
      || fail "wrong clock anchor on $1"
  }
  title_is() {
    local spec
    spec=$(jq -r ".[0] | \"\(.x),\(.y) \(.w)x100\"" "$OUT/$1.json")
    grim -g "$spec" "$OUT/$1.png"
    magick "$OUT/$1.png" -resize 300% "$OUT/$1-ocr.png"
    tesseract "$OUT/$1-ocr.png" "$OUT/$1" --psm 11 2>/dev/null
    grep -Fiq "$2" "$OUT/$1.txt" || fail "expected $2 in $1 photo (read $(head -c 200 "$OUT/$1.txt"))"
  }

  current=$(date +%B)
  following=$(date -d "$(date +%Y-%m-01) +1 month" +%B)
  click_clock HEADLESS-2 640
  expect HEADLESS-2 initial 325 650
  title_is initial "$current"

  # Wheel over the month grid, not over the scrollable events card underneath it.
  read -r x y < <(jq -r ".[0] | [.x + 120, .y + 140] | @tsv" "$OUT/initial.json")
  "$POINTER" 2560 720 move "$x" "$y" notch 1 >/dev/null
  settle_shell
  title_is initial "$following"

  click_clock HEADLESS-1 1250
  expect HEADLESS-1 retarget 850 1000
  title_is retarget "$following"

  "$NOCTALIA" msg panel-open calendar > /dev/null
  expect HEADLESS-1 socket 850 1000
  title_is socket "$following"

  click_clock HEADLESS-1 1250
  wait_for "the local clock did not close the calendar" no_panel
  click_clock HEADLESS-2 640
  expect HEADLESS-2 reopened 325 650
  title_is reopened "$current"
'
echo "PASS: the Calendar follows its clock, keeps the browsed month and still dismisses locally"
