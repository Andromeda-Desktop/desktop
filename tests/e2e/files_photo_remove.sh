#!/usr/bin/env bash
# Taking something out of a photo (rulebook 9.19). A stand-in answers for andromeda-photo-parts, so no model is needed. Fails when:
#   - without the helper, a stroke over a thing does not take it out, or the photo changes anywhere else,
#   - Try again gives no other filling, Bring back does not bring the thing back, or Ctrl+Z does not step through them,
#   - a second stroke made while the first place is being filled is lost, or Save does not wait for it,
#   - the saved photo still has the thing, or the next edit cannot bring it back,
#   - with the helper, a press does not take the thing out, or a press on its place does not choose that place.
# Shots go to $OUT (default ./artifacts/files-photo-remove).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/files-photo-remove}
source "$(dirname "$0")/lib.sh"
FILES=${FILES:-$ROOT/apps/files/build/andromeda-files}
POINTER=$ROOT/compositor/build-debug/tests/pointer-client
HOME_DIR=$RUNTIME/home
SRC=$HOME_DIR/Photos
boot_headless 1
mkdir -p "$OUT" "$SRC" "$HOME_DIR"
fail() { echo "FAIL: $*"; exit 1; }

# A wall with boards, a blue spot in the left half and a red one in the right half.
python3 -I - "$SRC/A_wall.jpg" <<'PY'
import sys
from PIL import Image, ImageDraw
picture = Image.new("RGB", (2400, 1600))
draw = ImageDraw.Draw(picture)
for y in range(0, 1600, 80):
    draw.rectangle((0, y, 2400, y + 79), fill=(150, 130, 100))
    draw.rectangle((0, y, 2400, y + 9), fill=(90, 76, 60))
draw.ellipse((520, 720, 680, 880), fill=(20, 40, 220))
draw.ellipse((1700, 700, 1900, 900), fill=(220, 30, 30))
picture.save(sys.argv[1], quality=95, subsampling=0)
PY

# The stand-in: `state`, `download` and `serve` as in system/crates/andromeda-photo-parts/src/main.rs.
cat > "$RUNTIME/parts-helper" <<'PY'
#!/usr/bin/env -S python3 -I
import os, struct, sys
here = os.path.dirname(os.path.abspath(__file__))
got = os.path.join(here, "model-here")
mode = sys.argv[1]
if mode == "state":
    print("ready 48000000")
elif mode == "download":
    for part in range(1, 5):
        print("have", part * 12000000, flush=True)
    open(got, "w").close()
    print("done", flush=True)
elif mode == "serve":
    data, out = sys.stdin.buffer, sys.stdout.buffer
    if os.path.exists(os.path.join(here, "no-memory")):
        out.write(b"\2"); out.flush()
        sys.exit(0)
    assert data.read(4) == b"APP1"
    width, height = struct.unpack("<II", data.read(8))
    assert len(data.read(width * height * 3)) == width * height * 3
    out.write(b"\1"); out.flush()
    while len(press := data.read(8)) == 8:
        if os.path.exists(os.path.join(here, "die")):
            sys.exit(1)
        u, v = struct.unpack("<ff", press)
        if v < 0.2:  # nothing up there
            out.write(b"\0"); out.flush()
            continue
        # The red thing, in the middle of the right half. Signed: 90 is in, 166 is out.
        out.write(b"\1" + b"".join(bytes(90 if abs(x - 192) < 14 and abs(y - 128) < 20 else 166 for x in range(256)) for y in range(256)))
        out.flush()
PY
chmod +x "$RUNTIME/parts-helper"

bus_info=$(dbus-daemon --config-file="$ROOT/tests/e2e/private-bus.conf" --fork --print-address=1 --print-pid=1)
BUS=$(sed -n 1p <<< "$bus_info")
BUS_PID=$(sed -n 2p <<< "$bus_info")
trap 'kill "$BUS_PID" 2> /dev/null || true; kill $(jobs -p) 2> /dev/null || true; wait 2> /dev/null; rm_runtime' EXIT

start() { # HELPER LOG
  LOG=$OUT/$2
  spawn env DBUS_SESSION_BUS_ADDRESS="$BUS" HOME="$HOME_DIR" XDG_STATE_HOME="$HOME_DIR/.local/state" \
    XDG_CONFIG_HOME="$HOME_DIR/.config" XDG_DATA_HOME="$HOME_DIR/.local/share" XDG_CACHE_HOME="$HOME_DIR/.cache" LC_ALL=C.UTF-8 \
    ANDROMEDA_LOG_LEVEL=debug DESK_FILES_GEOMETRY=1 ANDROMEDA_PHOTO_PARTS="$1" "$FILES" "$SRC" > "$LOG" 2>&1
  APP=$!
  wait_log 0 "first frame at" 10 || fail "the window drew no first frame"
  wait_log 0 "listed [0-9]+ in" 10 || fail "the folder did not list"
  run "$ANDROMEDA" settle > /dev/null
  keys tap 102                                  # Home
  # The details pane comes a double-click's time after the selection and moves the photo.
  wait_log 0 "details pane on mode docked" || fail "the details pane did not open"
  if [[ $2 == brush.log ]]; then                # the second start is in the Gallery again
    m=$(mark); keys mod control tap 5 mod none  # Ctrl+4
    wait_log "$m" "view gallery" || fail "Ctrl+4 did not open the Gallery"
  fi
  run "$ANDROMEDA" settle > /dev/null
  w=$(run "$ANDROMEDA" windows --json | jq -c '[.. | objects | select(.app_id? == "dev.andromeda.Files")][0]')
  m=$(mark); keys tap 18                        # E
  wait_log "$m" "photo edit ready 2400x1600 edited ${3:-0}" 10 || fail "E did not open the editor"
  wait_log "$m" "geometry photo-edit part-add " || fail "the editor offers no parts"
  wait_log "$m" "geometry photo-edit crop-end " || fail "the photo has no place"
  run "$ANDROMEDA" settle > /dev/null
}
stop() { kill "$APP" 2> /dev/null || true; wait "$APP" 2> /dev/null || true; }
mark() { wc -l < "$LOG"; }
keys() { run "$POINTER" 1280 720 keyboard-only "$@" > /dev/null; }
pointer() { run "$POINTER" 1280 720 "$@" > /dev/null; }
at() { # ID: the screen point of a control of the editor, as last logged
  local x y
  read -r x y <<< "$(grep -E "geometry photo-edit $1 " "$LOG" | tail -n 1 | awk '{print $(NF-1), $NF}')"
  [[ -n $x ]] || fail "no geometry for $1"
  echo "$(($(jq .x <<< "$w") + x)) $(($(jq .y <<< "$w") + y))"
}
press() { local x y; read -r x y <<< "$(at "$1")"; pointer move "$x" "$y" click 272; }
on() { # U V: a point of the photo, in hundredths of it
  local l t r b
  read -r l t r b <<< "$(at crop-start) $(at crop-end)"
  echo "$((l + (r - l) * $1 / 100)) $((t + (b - t) * $2 / 100))"
}
drag() { pointer move "$1" "$2" press 272 pause 30 move $(((($1 + $3)) / 2)) $(((($2 + $4)) / 2)) pause 30 move "$3" "$4" pause 30 release 272; }
look() { # SPOTS: which of them the saved photo has
  python3 -I - "$SRC/A_wall.jpg" "$1" <<'PY' || fail "the saved photo has the wrong spots"
import sys
from PIL import Image
i = Image.open(sys.argv[1]).convert("RGB")
def near(p, colour): return all(abs(a - b) < 40 for a, b in zip(p, colour))
blue = near(i.getpixel((600, 800)), (20, 40, 220))
red = near(i.getpixel((1800, 800)), (220, 30, 30))
# Where a spot went, the boards go on: light in their middle, dark at the top of each.
wall = [i.getpixel((x, y)) for x in (540, 600, 660) for y in (770, 850)]
print("blue", blue, "red", red, "wall", wall[:2], "corner", i.getpixel((1200, 40)))
wanted = sys.argv[2]
ok = blue == ("blue" in wanted) and red == ("red" in wanted) and near(i.getpixel((1200, 40)), (150, 130, 100))
if not blue:
    ok = ok and all(near(p, (150, 130, 100)) for p in wall)
sys.exit(not ok)
PY
}

# No helper: the brush does it.
start /nonexistent brush.log
m=$(mark); keys tap 6                         # 5: Remove
wait_log "$m" "photo edit group remove" || fail "5 does not open Remove"
wait_log "$m" "geometry photo-edit eraser " || fail "there is no brush"
run "$ANDROMEDA" settle > /dev/null
shot 1-open
m=$(mark); drag $(on 22 50) $(on 28 50)
wait_log "$m" "photo edit removed 1 in all, .* attempt 0" 15 || fail "a stroke takes nothing out"
run "$ANDROMEDA" settle > /dev/null
shot 2-gone
m=$(mark); press try-again
wait_log "$m" "photo edit removed 1 in all, .* attempt 1" 15 || fail "Try again gives nothing else"
m=$(mark); press bring-back
wait_log "$m" "photo edit .* marks 0$" || fail "Bring back does not bring it back"
m=$(mark); keys mod control tap 44 mod none   # Ctrl+Z: gone again
run "$ANDROMEDA" settle > /dev/null
# The second stroke does not wait for the first, and Save waits for both.
drag $(on 73 50) $(on 77 50)
keys mod control tap 44 mod none              # taken back while it goes, or after: the blue one alone is gone
m=$(mark); drag $(on 72 46) $(on 78 54); drag $(on 78 46) $(on 72 54)
keys mod control tap 31 mod none              # Ctrl+S
wait_log "$m" "photo edit removed 3 in all" 20 || fail "a stroke during the first one is lost"
wait_log "$m" "photo edit saved .* original 1" 20 || fail "Ctrl+S did not save after the last place was filled"
look none

# The next edit still knows both places.
m=$(mark); keys tap 18                        # E
wait_log "$m" "photo edit ready 2400x1600 edited 1" 10 || fail "the next edit does not start"
m=$(mark); keys tap 6
wait_log "$m" "photo edit group remove" || fail "5 does not open Remove again"
run "$ANDROMEDA" settle > /dev/null
m=$(mark); pointer move $(on 25 50) click 272
wait_log "$m" "photo edit place 1" || fail "a press on the place does not choose it"
run "$ANDROMEDA" settle > /dev/null
shot 3-chosen
m=$(mark); keys tap 111                       # Delete
wait_log "$m" "photo edit .* marks 0 removed 2" || fail "Delete does not bring the first one back"
m=$(mark); keys mod control tap 31 mod none
wait_log "$m" "photo edit saved .* original 1" 20 || fail "the second save did not end"
look blue
stop

# With the finder one press is enough.
rm -rf "$SRC"/A_wall.jpg "$HOME_DIR/.local/share/andromeda/originals"
python3 -I - "$SRC/A_wall.jpg" <<'PY'
import sys
from PIL import Image, ImageDraw
picture = Image.new("RGB", (2400, 1600), (150, 130, 100))
ImageDraw.Draw(picture).ellipse((1700, 700, 1900, 900), fill=(220, 30, 30))
picture.save(sys.argv[1], quality=95, subsampling=0)
PY
start "$RUNTIME/parts-helper" press.log
m=$(mark); keys tap 6
wait_log "$m" "photo finder 7" 10 || fail "the finder does not look at the photo"
m=$(mark); pointer move $(on 75 50) click 272
wait_log "$m" "photo edit removed 1 in all" 15 || fail "a press takes nothing out"
run "$ANDROMEDA" settle > /dev/null
shot 4-pressed
m=$(mark); pointer move $(on 75 10) click 272
wait_log "$m" "photo edit nothing found" || fail "a press on nothing is not noticed"
kill -0 "$APP" || fail "the app died"
echo "pass files_photo_remove"
