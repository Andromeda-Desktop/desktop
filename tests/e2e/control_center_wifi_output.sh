#!/usr/bin/env bash
# Retarget an empty Other network sheet, but never destroy an in-progress Wi-Fi form.
# Uses a private NetworkManager fixture; it never submits the form or contacts the host network.
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/control-center-wifi-output}
source "$(dirname "$0")/lib.sh"
export POINTER=$ROOT/compositor/build-debug/tests/pointer-client
export MOCK_NM="$ROOT/tests/e2e/mock_nm.py"
for tool in magick tesseract; do
  command -v "$tool" >/dev/null || { echo "SKIP: requires $tool"; exit 77; }
done
boot_headless 2

cat >> "$RUNTIME/home/.config/andromeda/shell/config.toml" <<'TOML'

[shell.panel]
control_center_placement = "attached"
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

[widget.control-center.actions]
left = "panel-toggle control-center"
TOML

BEFORE_NOCTALIA='
  : > "$OUT/calls.txt"
  MOCK_NM_PRIMARY=802-11-wireless python3 "$MOCK_NM" "$OUT/calls.txt" > "$OUT/mock.log" 2>&1 &
  wait_for "mock NetworkManager" grep -q ready "$OUT/mock.log"
' with_noctalia '
  layers() { "$ANDROMEDA" layers --json; }
  bars() { layers | jq -c "[.[] | select(.namespace == \"andromeda-bar-main\" and .mapped)] | sort_by(.x)"; }
  ready() { bars | jq -e "length == 2 and .[0].x < .[1].x" >/dev/null; }
  sheets() {
    layers | jq -c "[.[] | select((.namespace == \"andromeda-attached-panel\" or .namespace == \"andromeda-panel\") and .mapped)]"
  }
  fail() { echo "FAIL: $*" >&2; layers; "$NOCTALIA" msg panel-state; exit 1; }
  wait_for "expected two bars" ready
  bars > "$OUT/bars.json"
  # A pointer that stays: the shell binds one after it appears, and a click sent before that is lost.
  "$POINTER" 2560 720 pause 300000 > /dev/null 2>&1 &
  wait_for "the held pointer" grep -q "pointer: bound" "$OUT/noctalia.log"
  # The Control Center button ends the bar, which is 40 high under its shadow.
  click_bar() {
    local x y
    read -r x y < <(jq -r ".[$1] | [.x + .w - 18, .y + 20] | @tsv" "$OUT/bars.json")
    "$POINTER" 2560 720 move "$x" "$y" click 272 >/dev/null
  }
  shown() {
    local context=${2:-detail-wifi-other}
    [[ $("$NOCTALIA" msg panel-state) == "control-center $context" ]] &&
      sheets | jq -e --arg target "$1" "[.[].output] == [\$target]" >/dev/null
  }
  output() { jq -r ".[$1].output" "$OUT/bars.json"; }
  capture() {
    local x y w h
    read -r x y w h < <(sheets | jq -r ".[0] | [.x, .y, .w, .h] | @tsv")
    grim -g "$x,$y ${w}x${h}" "$OUT/$1.png"
    # The sheet is glass over the wallpaper: flatten its tone and enlarge the small field text before OCR.
    magick "$OUT/$1.png" -colorspace gray -normalize -resize 200% -bordercolor white -border 12 "$OUT/$1-ocr.png"
    tesseract "$OUT/$1-ocr.png" stdout --psm 11 > "$OUT/$1.txt" 2>/dev/null
  }
  "$POINTER" 2560 720 move $(($(jq ".[0].x" "$OUT/bars.json") + 600)) 300 pause 100 > /dev/null
  "$NOCTALIA" msg panel-open control-center detail-wifi-other > /dev/null
  wait_for "open Other network on A" shown "$(output 0)"
  click_bar 1
  wait_for "an untouched sheet can follow to B" shown "$(output 1)"
  settle_shell
  wtype "DraftFixture"
  typed() { capture typed && grep -iq DraftFixture "$OUT/typed.txt"; }
  # Diagnosis only: what the sheet shows when the text is not read, then after a second typing and after a click.
  told() { echo "READ $1:"; grep . "$OUT/typed.txt" | head -n 12; magick "$OUT/typed.png" -resize 120x -colorspace gray -format "size %wx%h mean %[fx:mean] sd %[fx:standard_deviation]\n" info:; }
  if ! poll_for 6 typed; then
    told "after typing"
    wtype "AgainFixture"; sleep 2; capture typed; told "after typing again"
    read -r sx sy sw < <(sheets | jq -r ".[0] | [.x, .y, .w] | @tsv")
    for dy in 90 110 130 150 170; do "$POINTER" 2560 720 move $((sx + sw / 2)) $((sy + dy)) click 272 > /dev/null; wtype "Z$dy"; done
    sleep 2; capture typed; told "after clicks down the sheet"
    fail "the network name received the fixture text"
  fi
  click_bar 0
  settle_shell
  shown "$(output 1)" || fail "Other network moved away from its draft"
  capture retained
  grep -iq DraftFixture "$OUT/retained.txt" || fail "network name was cleared"
  # Other is nested under Wi-Fi. A context toggle navigates in place, so Share/Hotspot
  # must remember that same parent when the visible sheet is moved to the other bar.
  from=1
  to=0
  "$NOCTALIA" msg panel-toggle control-center detail-wifi >/dev/null
  wait_for "Wi-Fi detail on the original output" shown "$(output "$from")" detail-wifi
  for detail in detail-wifi-share detail-hotspot; do
    "$NOCTALIA" msg panel-toggle control-center "$detail" >/dev/null
    wait_for "opened $detail from Wi-Fi" shown "$(output "$from")" "$detail"
    click_bar "$to"
    wait_for "$detail follows the other bar" shown "$(output "$to")" "$detail"
    settle_shell
    wtype -k Escape
    wait_for "Back from $detail returns to Wi-Fi on the same output" shown "$(output "$to")" detail-wifi
    tmp=$to
    to=$from
    from=$tmp
  done
  [[ -r $OUT/calls.txt ]] || fail "missing private network log"
  ! grep -Eq "^(Add|Activate|Deactivate)" "$OUT/calls.txt" || fail "the test issued a network change"
'
echo "PASS: empty sheet follows, draft stays put, and nested Wi-Fi Back survives a retarget"
