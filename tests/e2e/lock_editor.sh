#!/usr/bin/env bash
# The one editor and its two sides, pressed by the names of its tools. On the lock screen a look, a material, a layout
# and a picture show in a draft that Escape drops and Done saves; undo and redo walk its steps; a widget is added and
# moved with the arrow keys. From there it goes to the desktop and back with the same tab open and no window in
# between, dresses the desktop's clock, and one Done leaves both sides. Shots and logs go to $OUT
# (default ./artifacts/lock-editor).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/lock-editor}
source "$(dirname "$0")/lib.sh"
rm -rf "$OUT"
boot_headless 1
measured_at_scale_1
export WINDOW=${WINDOW:-$ROOT/compositor/build-debug/tests/unmap-client}
mkdir -p "$RUNTIME/home/Pictures/Walls"
python3 -I - "$RUNTIME/home/Pictures/Walls" <<'PY'
import sys
from PIL import Image
for name, top, bottom in (("dusk", (40, 60, 140), (230, 140, 80)), ("moss", (30, 80, 50), (160, 200, 120))):
    picture = Image.linear_gradient("L").resize((1280, 720))
    Image.composite(Image.new("RGB", picture.size, bottom), Image.new("RGB", picture.size, top), picture).save(
        f"{sys.argv[1]}/{name}.png")
PY
cat >> "$RUNTIME/home/.config/andromeda/shell/config.toml" <<CONFIG

[wallpaper]
directory = "$RUNTIME/home/Pictures/Walls"

[wallpaper.default]
path = "$RUNTIME/home/Pictures/Walls/dusk.png"

[desktop_widgets]
enabled = true
schema_version = 3
widget_order = ["clock"]

[desktop_widgets.widget.clock]
type = "clock"
output = "HEADLESS-1"
size = "medium"
column = 2
row = 0
CONFIG
export BEFORE_NOCTALIA=start_a11y_bus

with_noctalia '
  fail() { echo "FAIL: $*" >&2; exit 1; }
  msg() { "$NOCTALIA" msg "$@" 2>&1 || true; }
  WAIT_S=5
  opened() { grep -c "lock-editor.* keyboard focus" "$OUT/noctalia.log" | grep -qx "$1"; }
  closed() { grep -c "lock-editor.* closed" "$OUT/noctalia.log" | grep -qx "$1"; }
  mapped() { "$ANDROMEDA" layers --json | jq -e "any(.[]; .mapped and .namespace == \"$1\")" > /dev/null; }
  gone() { ! mapped "$1"; }
  keys() { for k in "$@"; do wtype -k "$k"; done; settle_shell; }
  # saved SECTION KEY VALUE: the value the shell would read now, by its files in order; "-": there is none.
  saved() {
    python3 -I - "$HOME" "$@" <<"PY"
import pathlib, sys, tomllib
home, section, key, wanted = pathlib.Path(sys.argv[1]), *sys.argv[2:]
now = "-"
for root in (home / ".config/andromeda/shell", home / ".local/state/andromeda/shell"):
    for file in sorted(root.rglob("*.toml")):
        table = tomllib.loads(file.read_text())
        for part in section.split("/"):
            table = table.get(part, {}) if isinstance(table, dict) else {}
        if key in table:
            now = str(table[key])
print(f"{section} {key} is {now}, wanted {wanted}", file=sys.stderr) if now != wanted else None
sys.exit(now != wanted)
PY
  }
  is() { wait_for "$1 $2 is not $3" saved "$1" "$2" "$3" 2> "$OUT/saved.txt" || { cat "$OUT/saved.txt" >&2; exit 1; }; }
  open_lock() {
    [[ $(msg lockscreen-widgets-edit) == ok ]] || fail "the editor refused to open"
    wait_for "the editor did not open" opened "$1"
    settle_shell
  }

  wtype -s 3600000 &
  FILL_COLOR=0xFFFF0000 "$WINDOW" red 700 400 > /dev/null 2>&1 &
  wait_for "the clock did not map" mapped "andromeda-desktop-widget-clock-clock"

  # Escape folds the tray, then drops what was tried.
  open_lock 1
  grim "$OUT/lock.png"
  press "Looks"
  press "Tall"
  stable_grim "$OUT/looks.png"
  keys Escape Escape
  wait_for "Escape did not close the editor" closed 1
  saved lockscreen clock_size - || fail "Escape saved the draft"

  # A look, a material of its own, a step back and on again.
  open_lock 2
  press "Looks"
  press "Tall"
  press "Soft"
  press "Undo"
  press "Clock"
  press "Tint"
  stable_grim "$OUT/clock.png"
  press "Undo"
  press "Redo"
  press "Done"
  wait_for "Done did not close the editor" closed 2
  is lockscreen clock_size 400
  is lockscreen clock_width 30
  is lockscreen clock_material tint

  # A layout and a picture of its own.
  open_lock 3
  press "Looks"
  press "Layout"
  press "Glance"
  press "Pictures"
  press "moss"
  stable_grim "$OUT/pictures.png"
  press "Done"
  wait_for "Done did not close the editor after the picture" closed 3
  is lockscreen layout glance
  is lockscreen wallpaper "$HOME/Pictures/Walls/moss.png"

  # The clock where the user puts it: it goes into the picture, and back to finding its own place.
  open_lock 4
  press "Clock"
  keys Left Left Down
  stable_grim "$OUT/moved.png"
  press "Undo"
  press "Redo"
  press "Done"
  wait_for "Done did not close the editor after the move" closed 4
  # "-": the default, which is the picture and a place of its own.
  is lockscreen layout -
  if saved lockscreen clock_place - 2> /dev/null; then fail "the place is not saved"; fi
  open_lock 5
  press "Clock"
  press "Automatic place"
  press "Depth"
  press "Stacked"
  stable_grim "$OUT/stacked.png"
  press "Done"
  wait_for "Done did not close the editor after the place" closed 5
  is lockscreen clock_place -
  is lockscreen clock_depth False
  is lockscreen clock_stacked True

  # A widget where the user puts it.
  open_lock 6
  press "Clock"
  press "Stacked"
  press "Depth"
  press "Widgets"
  press "Add Weather"
  keys Right Right
  stable_grim "$OUT/widgets.png"
  press "Done"
  wait_for "Done did not close the editor after the widget" closed 6
  is lockscreen placed True
  is lockscreen clock_depth -
  is lockscreen clock_stacked -
  grep -rqs "type = \"weather\"" "$HOME/.config/andromeda/shell" "$HOME/.local/state/andromeda/shell" || fail "the widget is not saved"

  # Own words: written, in ink, and saved; a second text that is taken back leaves nothing.
  open_lock 7
  press "Text"
  press "Another"
  wtype "Stay curious"
  settle_shell
  press "Solid"
  stable_grim "$OUT/text.png"
  press "Done"
  wait_for "Done did not close the editor after the text" closed 7
  grep -rqs "text = \"Stay curious\"" "$HOME/.config/andromeda/shell" "$HOME/.local/state/andromeda/shell" || fail "the text is not saved"
  # The words took the place of the time, which stands small over them.
  is lockscreen clock_size 56
  is lockscreen clock_place 500,130
  open_lock 8
  press "Text"
  press "Another"
  press "Undo"
  press "Done"
  wait_for "Done did not close the editor after the second text" closed 8
  [[ $(grep -rhs "type = \"words\"" "$HOME/.config/andromeda/shell" "$HOME/.local/state/andromeda/shell" | wc -l) == 1 ]] || fail "Undo left the second text"

  # Over to the desktop: its side is up before this one goes, and no window shows on the way.
  open_lock 9
  press "Looks"
  press "Desktop"
  wait_for "the desktop side did not open" mapped "andromeda-widget-edit"
  wait_for "the lock screen side stayed" gone "andromeda-lock-editor"
  press "Letter"
  # A look brings a clock of its own in place of the one that stood there.
  italic() { grep -rqs "face = \"italic\"" "$HOME/.local/state/andromeda/shell"; }
  upright() { ! italic; }
  wait_for "the look is not on the desktop" italic
  wait_for "the clock that stood there stayed" gone "andromeda-desktop-widget-clock-clock"
  press "Undo"
  wait_for "Undo left the clock of the look" upright
  wait_for "Undo did not bring the clock back" mapped "andromeda-desktop-widget-clock-clock"
  press "Pictures"
  press "moss"
  is wallpaper/default path "$HOME/Pictures/Walls/moss.png"
  stable_grim "$OUT/desktop.png"
  press "Undo"
  is wallpaper/default path "$HOME/Pictures/Walls/dusk.png"

  # And back, with one Done for both.
  press "Lock Screen"
  wait_for "the lock screen side did not open again" mapped "andromeda-lock-editor"
  mapped "andromeda-widget-edit" || fail "the desktop side went away under the lock screen"
  press "Done"
  wait_for "Done left the lock screen side" gone "andromeda-lock-editor"
  wait_for "Done left the desktop side" gone "andromeda-widget-edit"
  "$ANDROMEDA" windows --json | jq -e "length == 1" > /dev/null || fail "the window is gone"
'
echo "PASS: the editor drops, saves, undoes and changes sides; artifacts: $OUT"
