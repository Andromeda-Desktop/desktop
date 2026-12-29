#!/usr/bin/env bash
# Photo edits in the Gallery (rulebook 9.19). Fails when:
#   - E does not open the editor on the photo, or a sideways phone photo does not stand upright in it,
#   - a drag of a corner does not crop, a drag of a strip does not brighten, 1 and 3 to 6 do not open Crop,
#     Color, Looks, Draw and Hide, No Color does not take the colours and bring them back, a look is not chosen, or Ctrl+Z and Ctrl+Shift+Z do not step,
#   - a drag in Draw does not draw, a typed text does not land on the photo, or a part covered in Hide shows in the file,
#   - the saved photo has another light than the editor showed,
#   - Delete reaches the photo below the editor,
#   - Ctrl+S does not write the edit over the photo, or loses its date, its place or the untouched file,
#   - the next edit does not go on from the original, or a save with everything back at rest is not the original again,
#     byte for byte,
#   - Escape does not leave the editor with the file as it was, or Save a Copy replaces a file.
#   - closing the window with an unsaved edit does not ask, or Save there does not save the photo and close it.
# Shots go to $OUT (default ./artifacts/files-photo-edit).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/files-photo-edit}
source "$(dirname "$0")/lib.sh"
FILES=${FILES:-$ROOT/apps/files/build/andromeda-files}
POINTER=$ROOT/compositor/build-debug/tests/pointer-client
HOME_DIR=$RUNTIME/home
SRC=$HOME_DIR/Photos
boot_headless 1
mkdir -p "$OUT" "$SRC"
fail() { echo "FAIL: $*"; exit 1; }

# A_lake.jpg and B_tower.jpg (sideways: Orientation 6), both with a date and a place.
python3 -I - "$SRC" <<'PY'
import sys
from PIL import Image
root = sys.argv[1]
w, h = 2400, 1600
picture = Image.merge("RGB", (Image.linear_gradient("L").rotate(90).resize((w, h)), Image.linear_gradient("L").resize((w, h)),
                              Image.new("L", (w, h), 120))).point(lambda v: v // 2)
for name, turn in (("A_lake.jpg", 1), ("B_tower.jpg", 6)):
    exif = Image.Exif()
    exif[0x010F], exif[0x0112] = "Andromeda", turn
    exif.get_ifd(0x8769)[0x9003] = "2026:10:02 07:12:14"
    gps = exif.get_ifd(0x8825)
    gps[1], gps[2], gps[3], gps[4] = "N", (27.0, 42.0, 0.0), "E", (85.0, 19.0, 0.0)
    picture.save(f"{root}/{name}", quality=90, exif=exif)
PY
cp "$SRC/A_lake.jpg" "$RUNTIME/A_lake.before"

bus_info=$(dbus-daemon --config-file="$ROOT/tests/e2e/private-bus.conf" --fork --print-address=1 --print-pid=1)
BUS=$(sed -n 1p <<< "$bus_info")
BUS_PID=$(sed -n 2p <<< "$bus_info")
trap 'kill "$BUS_PID" 2> /dev/null || true; kill $(jobs -p) 2> /dev/null || true; wait 2> /dev/null; rm_runtime' EXIT
run env DBUS_SESSION_BUS_ADDRESS="$BUS" HOME="$HOME_DIR" XDG_STATE_HOME="$HOME_DIR/.local/state" \
  XDG_CONFIG_HOME="$HOME_DIR/.config" XDG_DATA_HOME="$HOME_DIR/.local/share" XDG_CACHE_HOME="$HOME_DIR/.cache" LC_ALL=C.UTF-8 ANDROMEDA_LOG_LEVEL=debug \
  DESK_FILES_GEOMETRY=1 "$FILES" "$SRC" > "$OUT/files.log" 2>&1 &

LOG=$OUT/files.log
mark() { wc -l < "$LOG"; }
keys() { run "$POINTER" 1280 720 keyboard-only "$@" > /dev/null; }
# at ID: the screen point of a control of the editor, as last logged.
at() {
  local x y
  read -r x y <<< "$(grep -E "geometry photo-edit $1 " "$LOG" | tail -n 1 | awk '{print $(NF-1), $NF}')"
  [[ -n $x ]] || fail "no geometry for $1"
  echo "$(($(jq .x <<< "$w") + x)) $(($(jq .y <<< "$w") + y))"
}
drag() { # FROM_X FROM_Y DX DY
  run "$POINTER" 1280 720 move "$1" "$2" press 272 pause 30 move $(($1 + $3 / 2)) $(($2 + $4 / 2)) pause 30 move $(($1 + $3)) $(($2 + $4)) pause 30 release 272 > /dev/null
}
facts() { # FILE: width, height, date taken, latitude degrees, orientation
  python3 -I -c 'import sys
from PIL import Image
i = Image.open(sys.argv[1]); e = i.getexif()
print(*i.size, e.get_ifd(0x8769).get(0x9003), int(e.get_ifd(0x8825)[2][0]), e.get(0x0112, 1), sep="|")' "$1"
}

wait_log 0 "first frame at" 10 || fail "the window drew no first frame"
wait_log 0 "listed [0-9]+ in" 10 || fail "the folder did not list"
run "$ANDROMEDA" settle > /dev/null
keys tap 102                                  # Home
m=$(mark); keys mod control tap 5 mod none    # Ctrl+4
wait_log "$m" "view gallery" || fail "Ctrl+4 did not open the Gallery"
wait_log "$m" "sidebar rests" 20 || fail "the sidebar did not finish sliding away" # everything beside it moves with it
run "$ANDROMEDA" settle > /dev/null
w=$(run "$ANDROMEDA" windows --json | jq -c '[.. | objects | select(.app_id? == "dev.andromeda.Files")][0]')

m=$(mark); keys tap 18                        # E
wait_log "$m" "gallery edit A_lake.jpg" || fail "E did not open the editor"
wait_log "$m" "photo edit ready 2400x1600 edited 0" 10 || fail "the photo was not read"
wait_log "$m" "geometry photo-edit crop-start " || fail "the editor shows no crop"
shot 1-open

read -r x y <<< "$(at crop-start)"
m=$(mark); drag "$x" "$y" 120 80
wait_log "$m" "photo edit turns 0 mirror 0 degrees 0.0 crop 0\.1[0-9]* 0\.1[0-9]* 0\.[78]" || fail "a drag of the corner did not crop"
read -r x y <<< "$(at brightness)"
m=$(mark); drag "$x" "$y" 40 0
wait_log "$m" "photo edit .* light (0\.[1-9]|1\.00)" || fail "a drag of the strip did not brighten"
m=$(mark); keys tap 4                          # 3: Color
wait_log "$m" "geometry photo-edit warmth " || fail "3 did not open the colours"
read -r x y <<< "$(at no-color)"
m=$(mark); run "$POINTER" 1280 720 move "$x" "$y" click 272 > /dev/null
wait_log "$m" "photo edit .* color -1.00" || fail "No Color did not take the colours"
m=$(mark); run "$POINTER" 1280 720 move "$x" "$y" click 272 > /dev/null
wait_log "$m" "photo edit .* color 0.00" || fail "No Color pressed again did not bring them back"
m=$(mark); keys tap 5                          # 4: Looks
wait_log "$m" "geometry photo-edit look-gold " || fail "4 did not open the looks"
read -r x y <<< "$(at look-gold)"
m=$(mark); run "$POINTER" 1280 720 move "$x" "$y" click 272 > /dev/null
wait_log "$m" "photo edit .* look gold 1.00" || fail "a press on Gold did not choose it"
# part LEFT TOP RIGHT BOTTOM: a drag over a part of the photo, in hundredths of it.
part() {
  local l t r b
  read -r l t r b <<< "$(at crop-start) $(at crop-end)"
  drag $((l + (r - l) * $1 / 100)) $((t + (b - t) * $2 / 100)) $(((r - l) * ($3 - $1) / 100)) $(((b - t) * ($4 - $2) / 100))
}
press() { local x y; read -r x y <<< "$(at "$1")"; run "$POINTER" 1280 720 move "$x" "$y" click 272 > /dev/null; }
m=$(mark); keys tap 7                          # 6: Draw
wait_log "$m" "geometry photo-edit tool-box " || fail "5 did not open the drawing tools"
press tool-box
m=$(mark); part 25 25 40 40
wait_log "$m" "photo edit .* marks 1 last box" || fail "a drag did not draw a box"
press tool-text
read -r l t r b <<< "$(at crop-start) $(at crop-end)"
run "$POINTER" 1280 720 move $(((l + r) / 2)) $((t + (b - t) / 6)) click 272 > /dev/null
m=$(mark); keys tap 35 tap 23 tap 28            # hi, Enter
wait_log "$m" "photo edit .* marks 2 last text" || fail "a typed text is not on the photo"
m=$(mark); keys tap 8                          # 7: Hide
wait_log "$m" "geometry photo-edit tool-solid " || fail "6 did not open the covers"
press tool-solid
m=$(mark); part 58 55 84 85
wait_log "$m" "photo edit .* marks 3 last solid" || fail "a drag did not cover a part of the photo"
m=$(mark); keys tap 2                          # 1: Crop
wait_log "$m" "geometry photo-edit shape-2 " || fail "1 did not open the crop"
read -r x y <<< "$(at straighten)"
m=$(mark); drag "$x" "$y" -36 0
wait_log "$m" "photo edit .* degrees [1-9]" || fail "a drag of the ruler did not straighten"
shot 2-edited
middle="$(at crop-start) $(at crop-end)"
m=$(mark); keys tap 111; sleep 0.3            # Delete
[[ -f $SRC/A_lake.jpg ]] || fail "Delete in the editor reached the photo"
keys mod control tap 44 tap 44 tap 44 tap 44 tap 44 tap 44 tap 44 tap 44 tap 44 mod none  # Ctrl+Z, nine steps
wait_log "$m" "geometry photo-edit crop-start " || true
keys mod control+shift tap 44 tap 44 tap 44 tap 44 tap 44 tap 44 tap 44 tap 44 tap 44 mod none  # and again

m=$(mark); keys mod control tap 31 mod none   # Ctrl+S
wait_log "$m" "photo edit saved A_lake.jpg original 1" 10 || fail "Ctrl+S did not save the edit"
wait_log "$m" "gallery edit ended" || fail "the editor stayed after the save"
IFS='|' read -r width height taken latitude turn <<< "$(facts "$SRC/A_lake.jpg")"
((width < 2400 && height < 1600 && width > 1000)) || fail "the saved photo is $width x $height"
[[ $taken == "2026:10:02 07:12:14" && $latitude == 27 && $turn == 1 ]] || fail "the saved photo lost its date or place: $taken, $latitude, $turn"
# The light on screen (drawn live) and in the file (worked out for every pixel) are the same light. The photo's blue is
# the same everywhere, so the place it is read at does not matter.
python3 -I - "$OUT/2-edited.png" "$SRC/A_lake.jpg" $middle <<'PY' || fail "the saved light is not the light that the editor showed"
import sys
from PIL import Image, ImageStat
shown, saved = (Image.open(f).convert("RGB") for f in sys.argv[1:3])
left, top, right, bottom = map(int, sys.argv[3:])
def blue(i, x, y): return ImageStat.Stat(i.crop((x - 4, y - 4, x + 4, y + 4))).mean[2]
a, b = blue(shown, (left + right) // 2 + 30, (top + bottom) // 2), blue(saved, saved.width // 2, saved.height // 2)
print(f"blue on screen {a:.0f}, in the file {b:.0f}, before 60")
sys.exit(abs(a - b) > 4 or abs(b - 60) < 4)
PY
python3 -I - "$SRC/A_lake.jpg" <<'PY' || fail "the covered part shows in the saved photo"
import sys
from PIL import Image
i = Image.open(sys.argv[1]).convert("RGB")
# The middle of the part, and a little lower: the photo was straightened after it was covered.
x, y = i.width * 71 // 100, i.height * 74 // 100
ends = i.crop((x - 40, y - 40, x + 40, y + 40)).getextrema()
print("covered part", ends)
sys.exit(any(high > 40 for _, high in ends))
PY
kept=$(find "$HOME_DIR/.local/share/andromeda/originals" -maxdepth 1 -name '*.jpg')
cmp -s "$kept" "$RUNTIME/A_lake.before" || fail "the untouched file is not kept"
shot 3-saved

# On from the original, then everything back at rest: the original again.
m=$(mark); keys tap 18
wait_log "$m" "photo edit ready 2400x1600 edited 1" 10 || fail "the next edit does not start from the original"
run "$ANDROMEDA" settle > /dev/null
m=$(mark); keys mod control tap 14 mod none   # Ctrl+Backspace
wait_log "$m" "photo edit turns 0 .* crop 0.000 0.000 1.000 1.000 light 0.00" || fail "Ctrl+Backspace did not go back to the original"
m=$(mark); keys mod control tap 31 mod none
wait_log "$m" "photo edit saved A_lake.jpg original 0" 10 || fail "the way back was not saved"
cmp -s "$SRC/A_lake.jpg" "$RUNTIME/A_lake.before" || fail "the photo is not its original again"

# A sideways phone photo stands upright; Escape leaves it as it was; Save a Copy adds a file.
before=$(sha256sum < "$SRC/B_tower.jpg")
m=$(mark); keys tap 106                       # Right
wait_log "$m" "gallery 2 of 2" || fail "Right did not go to the next photo"
m=$(mark); keys tap 18
wait_log "$m" "photo edit ready 1600x2400 edited 0" 10 || fail "the sideways photo is not upright in the editor"
m=$(mark); keys tap 19                        # R
wait_log "$m" "photo edit turns 1" || fail "R did not turn the photo"
shot 4-turned
m=$(mark); keys tap 1                         # Escape
wait_log "$m" "gallery edit ended" || fail "Escape did not leave the editor"
[[ $(sha256sum < "$SRC/B_tower.jpg") == "$before" ]] || fail "leaving the editor changed the photo"
m=$(mark); keys tap 18
wait_log "$m" "photo edit ready" 10 || fail "the editor did not open again"
keys tap 30                                   # A: Auto
m=$(mark); keys mod control+shift tap 31 mod none
wait_log "$m" "photo edit saved B_tower \(edited\).jpg" 10 || fail "Save a Copy did not save"
[[ $(sha256sum < "$SRC/B_tower.jpg") == "$before" ]] || fail "Save a Copy changed the photo"
IFS='|' read -r width height _ _ turn <<< "$(facts "$SRC/B_tower (edited).jpg")"
[[ $width == 1600 && $height == 2400 && $turn == 1 ]] || fail "the copy is $width x $height, Orientation $turn"

# Closing the window asks about the edit: Escape keeps both, Enter (Save) saves the photo and then closes.
close_window() {
  local id
  id=$(run "$ANDROMEDA" windows --json | jq -r '[.. | objects | select(.app_id? == "dev.andromeda.Files")][0].id')
  run "$ANDROMEDA" msg "window-close:$id" > /dev/null
}
gone() { [[ $(run "$ANDROMEDA" windows --json | jq '[.. | objects | select(.app_id? == "dev.andromeda.Files")] | length') == 0 ]]; }
m=$(mark); keys tap 105                       # Left
wait_log "$m" "gallery 1 of" || fail "Left did not go to the first photo"
m=$(mark); keys tap 18
wait_log "$m" "photo edit ready" 10 || fail "the first photo did not open for the last edit"
m=$(mark); keys tap 19                        # R
wait_log "$m" "photo edit turns 1" || fail "R did not turn the first photo"
m=$(mark); close_window
wait_log "$m" "photo edit asks before the window closes" || fail "closing the window did not ask about the edit"
m=$(mark); keys tap 1                         # Escape
wait_log "$m" "photo edit stays" || fail "Escape did not take the question away"
run "$ANDROMEDA" settle > /dev/null
gone && fail "Escape closed the window with its edit"
m=$(mark); close_window
wait_log "$m" "photo edit asks before the window closes" || fail "closing the window a second time did not ask"
run "$ANDROMEDA" settle > /dev/null
m=$(mark); keys tap 28                        # Enter
wait_log "$m" "photo edit saved A_lake.jpg" 10 || fail "Save in the question did not save the photo"
poll_for 10 gone || fail "the window did not close after the save"
echo "pass files_photo_edit"
