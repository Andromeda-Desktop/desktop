#!/usr/bin/env bash
# Widgets are changed where they stand: a drag moves one, a right click on one opens its menu, and a right click on
# empty desktop opens the desktop's menu everywhere, beside the dock and with the icons off too. The editor covers the
# whole screen with no window, bar or dock over it, and leaving it brings them back. A drag also reaches another screen.
# Shots and logs go to $OUT (default ./artifacts/desktop-widgets-in-place).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/desktop-widgets-in-place}
source "$(dirname "$0")/lib.sh"
export POINTER=${POINTER:-$ROOT/compositor/build-debug/tests/pointer-client}
export WINDOW=${WINDOW:-$ROOT/compositor/build-debug/tests/unmap-client}

run_desktop() { # NAME ICONS(true or false) OUTPUTS SCRIPT
  (
    export OUT=$OUT/$1
    # A home of its own: what the other run saved would be its layout.
    RUNTIME=$RUNTIME/$1
    mkdir -p "$RUNTIME"
    boot_headless "$3"
    measured_at_scale_1
    cat >> "$RUNTIME/home/.config/andromeda/shell/config.toml" <<CONFIG

[desktop_icons]
enabled = $2

[wallpaper.default]
path = "color:#3060c0"

[desktop_widgets]
enabled = true
schema_version = 3
widget_order = ["focus", "month"]

[desktop_widgets.widget.focus]
type = "focus"
output = "HEADLESS-1"
size = "small"
column = 2
row = 0

[desktop_widgets.widget.month]
type = "month"
output = "HEADLESS-1"
size = "small"
column = 3
row = 0
CONFIG
    export POINTER WINDOW
    export BEFORE_NOCTALIA=start_a11y_bus
    with_noctalia "$HELPERS$4"
  )
}

HELPERS='
  fail() { echo "FAIL: $*" >&2; exit 1; }
  WAIT_S=5
  point() { "$POINTER" 1280 720 "$@" > /dev/null; settle_shell; }
  layer() { "$ANDROMEDA" layers --json | jq -r "[.[] | select(.mapped and (.namespace | test(\"$1\")))][0] | \"\(.x) \(.y)\""; }
  mapped() { [[ $(layer "$1") != "null null" ]]; }
  saved() { cat "$HOME"/.local/state/andromeda/shell/*.toml 2> /dev/null; }
  # The saved column and row of a widget; nothing once it is removed.
  place_of() {
    saved | awk -v name="[desktop_widgets.widget.$1]" "\$1 ~ /^\\[/ { on = (\$1 == name) } on && \$1 == \"column\" { c = \$3 } on && \$1 == \"row\" { r = \$3 } END { if (c != \"\") print c, r }"
  }
  gone() { ! mapped "$1"; }
'
ONE_SCREEN='
  # A keyboard held for the whole test keeps the shell bound to it.
  tail -f /dev/null | "$POINTER" 1280 720 keyboard-only mod none hold > /dev/null &
  FILL_COLOR=0xFFFF0000 "$WINDOW" red 700 400 > /dev/null 2>&1 &
  window=$!
  wait_for "the widgets did not map" mapped "desktop-widget-month"
  wait_for "the window did not map" bash -c "[[ \$(\"$ANDROMEDA\" windows --json | jq length) == 1 ]]"
  settle_shell

  # Empty desktop, far down in a corner beside the dock: the menu opens and leads to the editor.
  point move 12 708 click 273
  grim "$OUT/corner-menu.png"
  press "Edit Widgets"
  wait_for "the editor did not open from the corner of the desktop" mapped "andromeda-widget-edit"
  settle_shell
  [[ $(layer andromeda-widget-edit) == "0 0" ]] || fail "the editor starts at $(layer andromeda-widget-edit)"
  stable_grim "$OUT/editor.png"
  python3 -I - "$OUT/editor.png" <<PY || fail "a window shows over the editor"
import sys
from PIL import Image
image = Image.open(sys.argv[1]).convert("RGB")
red = [1 for count, (r, g, b) in image.getcolors(image.width * image.height) if r > 200 and g < 40 and b < 40]
sys.exit(bool(red))
PY
  press "Done"
  wait_for "the editor did not close" gone "andromeda-widget-edit"
  mapped "andromeda-bar" || fail "the bar did not come back"
  kill "$window"; wait "$window" 2> /dev/null || true
  settle_shell

  # A drag moves the widget and saves its place; the press does not start its timer.
  read -r x y < <(layer "desktop-widget-focus")
  "$POINTER" 1280 720 move $((x + 80)) $((y + 40)) press 272 move $((x + 90)) $((y + 60)) move $((x + 200)) $((y + 200)) \
    pause 200 move $((x + 256)) $((y + 216)) pause 2500 release 272 > /dev/null &
  drag=$!
  wait_for "no frame shows where the widget will lie" mapped "andromeda-widget-drop"
  grim "$OUT/drag.png"
  wait "$drag"
  moved() { [[ $(place_of focus) == "3 1" ]]; }
  wait_for "the drag did not save the widget in column 3, row 1 (it is at $(place_of focus))" moved
  wait_for "the frame stayed after the drop" gone "andromeda-widget-drop"

  # Its own menu: remove it.
  read -r x y < <(layer "desktop-widget-month")
  point move $((x + 80)) $((y + 80)) click 273
  grim "$OUT/widget-menu.png"
  press "Remove Widget"
  wait_for "the widget stayed" gone "desktop-widget-month"
  [[ -z $(place_of month) ]] || fail "the removed widget is still saved"
'

# The second screen lies left of the first. A drop there gives the widget a surface on it.
TWO_SCREENS='
  output_of() { "$ANDROMEDA" layers --json | jq -r "[.[] | select(.mapped and (.namespace | test(\"$1\")))][0].output"; }
  wait_for "the widgets did not map" mapped "desktop-widget-focus"
  settle_shell
  read -r x y < <(layer "desktop-widget-focus")
  ((x > 1280)) || fail "the widget is at $x, not on the right screen"
  "$POINTER" 2560 720 move $((x + 80)) $((y + 40)) press 272 move $((x + 60)) $((y + 60)) move 1400 300 pause 100 \
    move 700 300 pause 200 release 272 > /dev/null
  there() { [[ $(output_of desktop-widget-focus) == HEADLESS-2 ]]; }
  wait_for "the widget did not go to the other screen" there
  gone "andromeda-widget-drop" || fail "the frame stayed after the drop"
  "$NOCTALIA" msg status > /dev/null || fail "the shell did not survive the drop"
'

run_desktop icons true 1 "$ONE_SCREEN"
run_desktop no-icons false 1 "$ONE_SCREEN"
run_desktop two-screens true 2 "$TWO_SCREENS"
echo "PASS; artifacts: $OUT"
