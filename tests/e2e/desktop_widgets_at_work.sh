#!/usr/bin/env bash
# Widgets that take work off the user, used on the desktop itself: a task typed into the To-do widget lands in its note
# and a press on its check ticks it there; a file dragged out of Recent files reaches another app; and the clock is moved
# by a few pixels, not a whole cell. Shots and logs go to $OUT (default ./artifacts/desktop-widgets-at-work).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/desktop-widgets-at-work}
source "$(dirname "$0")/lib.sh"
export POINTER=${POINTER:-$ROOT/compositor/build-debug/tests/pointer-client}

boot_headless 1
measured_at_scale_1
H=$RUNTIME/home
mkdir -p "$H/Downloads"
echo plan > "$H/Downloads/plan.txt"
cat >> "$H/.config/andromeda/shell/config.toml" <<'CONFIG'

[desktop_icons]
enabled = false

[wallpaper.default]
path = "color:#3060c0"

[desktop_widgets]
enabled = true
schema_version = 3
widget_order = ["todo", "files", "clock"]

[desktop_widgets.widget.todo]
type = "todo"
output = "HEADLESS-1"
size = "medium"
column = 0
row = 0

[desktop_widgets.widget.files]
type = "recent_files"
output = "HEADLESS-1"
size = "small"
column = 0
row = 1

[desktop_widgets.widget.clock]
type = "clock"
output = "HEADLESS-1"
size = "medium"
column = 4
row = 0

[desktop_widgets.widget.clock.settings]
size = 80.0
CONFIG

with_noctalia '
  fail() { echo "FAIL: $*" >&2; exit 1; }
  WAIT_S=5
  layer() { "$ANDROMEDA" layers --json | jq -r "[.[] | select(.mapped and (.namespace | test(\"$1\")))][0] | \"\(.x) \(.y)\""; }
  mapped() { [[ $(layer "$1") != "null null" ]]; }
  note() { cat "$HOME/Documents/Notes/To-do.md" 2> /dev/null; }
  has() { note | grep -qxF -- "$1"; }
  tail -f /dev/null | "$POINTER" 1280 720 keyboard-only mod none hold > /dev/null &
  wait_for "the widgets did not map" mapped "desktop-widget-clock"
  settle_shell

  read -r x y < <(layer "desktop-widget-todo")
  "$POINTER" 1280 720 move $((x + 120)) $((y + 132)) click 272 > /dev/null
  settle_shell
  wtype "Buy rice"
  wtype -k Return
  wait_for "the task is not in the note" has "- [ ] Buy rice"
  settle_shell
  grim "$OUT/task.png"
  "$POINTER" 1280 720 move $((x + 28)) $((y + 53)) click 272 > /dev/null
  wait_for "the check did not tick the task" has "- [x] Buy rice"

  # A window beside the widget takes the file.
  GDK_BACKEND=wayland python3 -I "'"$ROOT"'/tests/e2e/dnd_app.py" dnd-app "$HOME/Downloads/plan.txt" > "$OUT/dnd-app.log" 2>&1 &
  app=$!
  wait_for "the app did not map" bash -c "[[ \$(\"$ANDROMEDA\" windows --json | jq length) == 1 ]]"
  settle_shell
  read -r wx wy ww wh < <("$ANDROMEDA" windows --json | jq -r ".[0] | \"\(.x) \(.y) \(.w) \(.h)\"")
  read -r x y < <(layer "desktop-widget-recent_files")
  "$POINTER" 1280 720 move $((x + 60)) $((y + 55)) press 272 pause 100 move $((x + 80)) $((y + 70)) pause 100 \
    move $((wx + ww * 3 / 4 - 20)) $((wy + wh / 2)) pause 200 move $((wx + ww * 3 / 4)) $((wy + wh / 2)) pause 300 \
    release 272 > /dev/null
  wait_for "the file did not reach the app" grep -q "^dropped file://.*/Downloads/plan.txt" "$OUT/dnd-app.log"
  [[ -f $HOME/Downloads/plan.txt ]] || fail "the file is gone from its folder"
  kill "$app"; wait "$app" 2> /dev/null || true
  settle_shell

  read -r x y < <(layer "desktop-widget-clock")
  "$POINTER" 1280 720 move $((x + 100)) $((y + 60)) press 272 move $((x + 90)) $((y + 70)) move $((x + 60)) $((y + 100)) \
    pause 300 release 272 > /dev/null
  settle_shell
  read -r nx ny < <(layer "desktop-widget-clock")
  ((nx - x >= -48 && nx - x <= -32 && ny - y >= 32 && ny - y <= 48)) || fail "the clock went from $x $y to $nx $ny"
  grim "$OUT/clock.png"
'
echo "PASS; artifacts: $OUT"
