#!/usr/bin/env bash
# A camera's raw file in the Gallery (rulebook 9.19). A stand-in answers for andromeda-raw, so LibRaw is not needed. Fails when:
#   - the raw file does not open at once on the picture that the camera keeps in it,
#   - Save as Photo does not work without a change, or does not wait for the photo made from the raw data,
#   - the raw file changes, or the new photo beside it loses its date,
#   - the next edit does not go on from the last one, or Highlights bring back nothing of what was past white,
#   - without the helper the camera's own picture cannot be edited, or a file without any picture leaves the window empty.
# Shots go to $OUT (default ./artifacts/files-photo-raw).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/files-photo-raw}
source "$(dirname "$0")/lib.sh"
FILES=${FILES:-$ROOT/apps/files/build/andromeda-files}
POINTER=$ROOT/compositor/build-debug/tests/pointer-client
HOME_DIR=$RUNTIME/home
SRC=$HOME_DIR/Photos
boot_headless 1
mkdir -p "$OUT" "$SRC" "$HOME_DIR"
fail() { echo "FAIL: $*"; exit 1; }

# The file: the camera's data, its picture (a grey ground under a white sky) and the date.
python3 -I - "$SRC/Aurora.NEF" <<'PY'
import io, struct, sys
from PIL import Image, ImageDraw
picture = Image.new("RGB", (3000, 2000), (100, 100, 100))
ImageDraw.Draw(picture).rectangle((0, 0, 3000, 900), fill=(255, 255, 255))
jpeg = io.BytesIO()
picture.save(jpeg, "JPEG", quality=92, subsampling=0)
jpeg = jpeg.getvalue()
camera, date = b"NIKON D4\0", b"2015:02:28 20:51:22\0"
def block(at, tags, more=b""):  # tags: name, type, count, value
    return struct.pack("<H", len(tags)) + b"".join(struct.pack("<HHII", *t) for t in tags) + b"\0" * 4 + more
first, exif = 8, 200
picture_at = 400
data = b"II*\0" + struct.pack("<I", first)
data += block(first, [(0x0110, 2, len(camera), 150), (0x0201, 4, 1, picture_at), (0x0202, 4, 1, len(jpeg)), (0x8769, 4, 1, exif)])
data = data.ljust(150, b"\0") + camera
data = data.ljust(exif, b"\0") + block(exif, [(0x9003, 2, len(date), 300)])
data = data.ljust(300, b"\0") + date
open(sys.argv[1], "wb").write(data.ljust(picture_at, b"\0") + jpeg + b"raw data" * 1000)
PY
BEFORE=$(sha256sum < "$SRC/Aurora.NEF")

# The stand-in: `develop` as in system/crates/andromeda-raw/src/main.rs. The photo gets a green corner to know it by, and past
# the white of the sky there is blue. It takes two seconds.
cat > "$RUNTIME/raw-helper" <<'PY'
#!/usr/bin/env -S python3 -I
import math, struct, sys, time
from PIL import Image, ImageDraw
data, out = sys.stdin.buffer, sys.stdout.buffer
assert sys.argv[1] == "develop"
size, = struct.unpack("<Q", data.read(8))
assert data.read(size).endswith(b"raw data")
width, height, w, h = struct.unpack("<IIII", data.read(16))
assert (width, height) == (3000, 2000) and max(w, h) <= 1600 and len(data.read(w * h * 4)) == w * h * 4
time.sleep(2)
def far(v): return round(math.log2(1 + 64 * v) / 8.005625 * 255)
shown = Image.new("RGBA", (width, height), (100, 100, 100, 255))
ImageDraw.Draw(shown).rectangle((0, 0, width, 900), fill=(255, 255, 255, 255))
ImageDraw.Draw(shown).rectangle((0, height - 200, 200, height), fill=(0, 200, 0, 255))
beyond = Image.new("RGBA", (width, height), (0, 0, 0, 0))
ImageDraw.Draw(beyond).rectangle((0, 0, width, 900), fill=(far(1.1), far(1.3), far(2.0), 255))
out.write(struct.pack("<II", width, height) + shown.tobytes() + beyond.tobytes())
PY
chmod +x "$RUNTIME/raw-helper"

bus_info=$(dbus-daemon --config-file="$ROOT/tests/e2e/private-bus.conf" --fork --print-address=1 --print-pid=1)
BUS=$(sed -n 1p <<< "$bus_info")
BUS_PID=$(sed -n 2p <<< "$bus_info")
trap 'kill "$BUS_PID" 2> /dev/null || true; kill $(jobs -p) 2> /dev/null || true; wait 2> /dev/null; rm_runtime' EXIT

start() { # HELPER LOG WHAT
  LOG=$OUT/$2
  spawn env DBUS_SESSION_BUS_ADDRESS="$BUS" HOME="$HOME_DIR" XDG_STATE_HOME="$HOME_DIR/.local/state" \
    XDG_CONFIG_HOME="$HOME_DIR/.config" XDG_DATA_HOME="$HOME_DIR/.local/share" XDG_CACHE_HOME="$HOME_DIR/.cache" LC_ALL=C.UTF-8 \
    ANDROMEDA_LOG_LEVEL=debug DESK_FILES_GEOMETRY=1 ANDROMEDA_PHOTO_PARTS=/nonexistent ANDROMEDA_RAW="$1" \
    "$FILES" --action=gallery "$SRC/Aurora.NEF" > "$LOG" 2>&1
  APP=$!
  wait_log 0 "first frame at" 10 || fail "the window drew no first frame"
  wait_log 0 "${3:-gallery photo aspect 1.50}" 10 || fail "the camera's picture does not show, or a missing one is not noticed"
  run "$ANDROMEDA" settle > /dev/null
  w=$(run "$ANDROMEDA" windows --json | jq -c '[.. | objects | select((.app_id? // "") | startswith("dev.andromeda."))][0]')
}
edit() {
  m=$(mark); keys tap 18                        # E
  wait_log "$m" "photo edit ready 3000x2000 edited 0" 10 || fail "E did not open the editor"
}
stop() { kill "$APP" 2> /dev/null || true; wait "$APP" 2> /dev/null || true; }
mark() { wc -l < "$LOG"; }
keys() { run "$POINTER" 1280 720 keyboard-only "$@" > /dev/null; }
at() { # ID: the screen point of a control of the editor, as last logged
  local x y
  read -r x y <<< "$(grep -E "geometry photo-edit $1 " "$LOG" | tail -n 1 | awk '{print $(NF-1), $NF}')"
  [[ -n $x ]] || fail "no geometry for $1"
  echo "$(($(jq .x <<< "$w") + x)) $(($(jq .y <<< "$w") + y))"
}
look() { # FILE CORNER SKY: what the new photo holds, "white" or "blue"
  python3 -I - "$SRC/$1" "$2" "$3" <<'PY' || fail "$1 is not the photo it should be"
import sys
from PIL import Image
i = Image.open(sys.argv[1]).convert("RGB")
corner, sky = i.getpixel((100, 1900)), i.getpixel((1500, 400))
date = Image.open(sys.argv[1]).getexif().get_ifd(0x8769).get(0x9003)
print(sys.argv[1].rsplit("/", 1)[1], i.size, "corner", corner, "sky", sky, "date", date)
green = corner[1] > corner[0] + 60
blue = sky[2] > sky[0] + 15
sys.exit(not (i.size == (3000, 2000) and green == (sys.argv[2] == "green") and blue == (sys.argv[3] == "blue") and
              (blue or min(sky) > 245) and date == "2015:02:28 20:51:22"))
PY
  [[ $(sha256sum < "$SRC/Aurora.NEF") == "$BEFORE" ]] || fail "the raw file changed"
}

start "$RUNTIME/raw-helper" raw.log
shot 1-camera
edit
keys mod control tap 31 mod none              # Ctrl+S, unchanged and before the photo is made
grep -q "raw photo developed" "$LOG" && fail "the stand-in was too quick for this test"
wait_log "$m" "raw photo developed 1" 20 || fail "the raw data is not used"
wait_log "$m" "photo edit saved .* original 0" 20 || fail "the save does not come after it"
look Aurora.jpg green white

edit
wait_log "$m" "raw photo developed 1" 20 || fail "the raw data is not used the second time"
wait_log "$m" "geometry photo-edit highlights " || fail "there are no Highlights"
run "$ANDROMEDA" settle > /dev/null
read -r x y <<< "$(at highlights)"
m=$(mark)
run "$POINTER" 1280 720 move "$x" "$y" press 272 pause 30 move $((x - 40)) "$y" pause 30 move $((x - 90)) "$y" pause 30 release 272 > /dev/null
wait_log "$m" "photo edit .* light 0.00 0.00 -[0-9.]+ 0.00" || fail "Highlights do not follow the drag"
run "$ANDROMEDA" settle > /dev/null
shot 2-highlights
m=$(mark); keys mod control tap 31 mod none
wait_log "$m" "photo edit saved .* original 0" 20 || fail "the second save did not end"
look "Aurora (edited).jpg" green blue
edit
wait_log "$m" "raw photo developed 1" 20 || fail "the raw data is not used the third time"
m=$(mark); keys mod control tap 31 mod none   # what was done to it last is still there
wait_log "$m" "photo edit saved .* original 0" 20 || fail "the third save did not end"
look "Aurora (edited 2).jpg" green blue
stop

rm "$SRC"/*.jpg; rm -rf "$HOME_DIR/.local/share/andromeda/originals"
start /nonexistent camera.log
edit
wait_log "$m" "raw photo developed 0" 20 || fail "a missing helper is not noticed"
m=$(mark); keys mod control tap 31 mod none
wait_log "$m" "photo edit saved .* original 0" 20 || fail "the camera's picture is not saved"
look Aurora.jpg grey white
# A file that no part of the desktop can read says so, in place of an empty window.
stop
head -c 5000 /dev/zero > "$SRC/Aurora.NEF"
start /nonexistent unread.log "gallery photo cannot be shown"
shot 3-unread
kill -0 "$APP" || fail "the app died"
echo "pass files_photo_raw"
