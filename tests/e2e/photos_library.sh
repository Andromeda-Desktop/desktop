#!/usr/bin/env bash
# Photos: the library page (docs/design/rulebook/09c-launcher-lock-cc.md 9.20). Fails when:
#   - the library does not hold the photos and videos of every folder below Pictures, the one taken last first,
#   - a photo that arrives while the window is open does not show by itself,
#   - a press on a photo does not open it, or Escape does not come back to the page,
#   - Right does not step from folder to folder in the order the photos were taken, or R does not turn the one in view,
#   - a photo that is gone does not give way to the next one,
#   - a press on a photo's round mark does not pick it, or a drag from there does not pick a run,
#   - Star in the bar does not star what is picked, or Starred does not show it,
#   - Videos and Places do not show theirs, or a place's title does not open the place,
#   - typing does not search by month, or Escape does not clear the search,
#   - a press on the years at the side does not go there.
# Shots go to $OUT (default ./artifacts/photos-library).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/photos-library}
source "$(dirname "$0")/lib.sh"
FILES=${FILES:-$ROOT/apps/files/build/andromeda-files}
POINTER=${POINTER:-$ROOT/compositor/build-debug/tests/pointer-client}
HOME_DIR=$RUNTIME/home
PICTURES=$HOME_DIR/Pictures
LOG=$OUT/photos.log
boot_headless 1
mkdir -p "$OUT" "$HOME_DIR/.config" "$PICTURES/Camera" "$PICTURES/Trip"
printf 'XDG_PICTURES_DIR="$HOME/Pictures"\n' > "$HOME_DIR/.config/user-dirs.dirs"
fail() { echo "FAIL: $*"; exit 1; }

# photo FILE DATE [LATITUDE LONGITUDE]: a 960 x 640 JPEG with that date and place in its EXIF.
photo() {
  python3 -I - "$@" <<'PY'
import struct, subprocess, sys
path, date, *place = sys.argv[1:]
w, h = 960, 640
seed = sum(map(ord, path + date))
rows = b"".join(bytes(((x * 255 // w + seed) % 256, y * 255 // h, seed * 7 % 256)[c] for x in range(w) for c in range(3)) for y in range(h))
jpeg = subprocess.run(["cjpeg", "-quality", "85"], input=b"P6 %d %d 255\n" % (w, h) + rows, capture_output=True, check=True).stdout
def ifd(entries, base):
    head, data, data_at = struct.pack("<H", len(entries)), b"", base + 2 + 12 * len(entries) + 4
    for tag, typ, count, value in entries:
        head += struct.pack("<HHI", tag, typ, count) + (value.ljust(4, b"\0") if len(value) <= 4 else struct.pack("<I", data_at + len(data)))
        data += value if len(value) > 4 else b""
    return head + struct.pack("<I", 0) + data
def degrees(v):
    v = float(v)
    return struct.pack("<IIIIII", int(v), 1, int(v % 1 * 60), 1, 0, 1)
taken = date.encode() + b"\0"
entries = lambda gps: [(0x0112, 3, 1, struct.pack("<H", 1)), (0x0132, 2, len(taken), taken)] + ([(0x8825, 4, 1, struct.pack("<I", gps))] if place else [])
gps_at = 8 + len(ifd(entries(0), 8))
gps = [(1, 2, 2, b"N\0"), (2, 5, 3, degrees(place[0])), (3, 2, 2, b"E\0"), (4, 5, 3, degrees(place[1]))] if place else []
tiff = b"II*\0" + struct.pack("<I", 8) + ifd(entries(gps_at), 8) + (ifd(gps, gps_at) if place else b"")
app1 = b"Exif\0\0" + tiff
with open(path, "wb") as f:
    f.write(jpeg[:2] + b"\xff\xe1" + struct.pack(">H", len(app1) + 2) + app1 + jpeg[2:])
PY
}
photo "$PICTURES/Camera/z.jpg" "2026:06:12 10:00:00" 27.7172 85.3240
photo "$PICTURES/Trip/a.jpg" "2026:06:12 09:00:00" 27.7172 85.3240
photo "$PICTURES/Camera/y.jpg" "2026:06:11 10:00:00"
photo "$PICTURES/Trip/b.jpg" "2024:02:03 10:00:00" 28.2096 83.9856
ffmpeg -loglevel error -f lavfi -i testsrc=duration=2:size=640x360:rate=30 -c:v libx264 -pix_fmt yuv420p "$PICTURES/Trip/VID_20250101_100000.mp4"

mark() { wc -l < "$LOG"; }
keys() { run "$POINTER" 1280 720 keyboard-only "$@" > /dev/null; }
window() { run "$ANDROMEDA" windows --json | jq -c '[.. | objects | select(.app_id? == "dev.andromeda.Photos")][0]'; }
at() { # NAME DX DY: where the last geometry line of that name is on the screen, moved by DX, DY
  local x y w
  w=$(window)
  read -r x y _ <<< "$(grep -E "geometry $1 " "$LOG" | tail -n 1 | sed "s/.*geometry $1 //")"
  echo $(($(jq .x <<< "$w") + x + ${2:-0})) $(($(jq .y <<< "$w") + y + ${3:-0}))
}
press() { run "$POINTER" 1280 720 move $(at "$@") click 272 > /dev/null; }

run env HOME="$HOME_DIR" DBUS_SESSION_BUS_ADDRESS="$BUS_ADDRESS" XDG_CONFIG_HOME="$HOME_DIR/.config" LC_ALL=C.UTF-8 TZ=UTC \
  ANDROMEDA_LOG_LEVEL=debug DESK_FILES_GEOMETRY=1 "$FILES" --action=gallery > "$LOG" 2>&1 &
wait_log 0 "first frame at" 10 || fail "the window drew no first frame"
wait_log 0 "photos: 4 images, 1 videos" 10 || fail "the library does not hold the photos and videos of every folder"
wait_log 0 "photos page 5 tab 0" 3 || fail "the page does not show them"
wait_log 0 "geometry photo 4 " 5 || fail "the page laid out no photos"
run "$ANDROMEDA" settle > /dev/null
shot 1-library

m=$(mark); photo "$PICTURES/Trip/c.jpg" "2023:07:01 08:00:00"
wait_log "$m" "photos page 6 tab 0" 6 || fail "a new photo does not show by itself"
wait_log "$m" "library.* 1 opened" 3 || fail "a new photo has every other one read again"
run "$ANDROMEDA" settle > /dev/null

# One photo: a press opens it, the keys go through the library in the order it was taken, Escape comes back.
m=$(mark); press "photo 0" 60 60
wait_log "$m" "gallery 1 of 6" 5 || fail "a press does not open the photo"
m=$(mark); keys tap 106
wait_log "$m" "gallery 2 of 6" 5 || fail "Right does not step from one folder to the next"
m=$(mark); keys pause 400 tap 19
wait_log "$m" "gallery photo aspect 0\.67" 5 || fail "R does not turn the photo in view"
wait_log "$m" "photos page 6" 5 || fail "the library did not read the turned photo again"
m=$(mark); rm "$PICTURES/Trip/a.jpg"
wait_log "$m" "gallery 2 of 5" 6 || fail "the next photo does not take the place of one that is gone"
shot 2-one
m=$(mark); keys tap 1
wait_log "$m" "view icons" 3 || fail "Escape does not come back to the library"
run "$ANDROMEDA" settle > /dev/null

# Picking: the round mark, a run by dragging from one, and the bar.
m=$(mark); press "photo 0" 16 16
wait_log "$m" "photos picked 1$" 3 || fail "the round mark does not pick a photo"
m=$(mark); keys tap 1
wait_log "$m" "photos picked 0$" 3 || fail "Escape does not let go of what is picked"
m=$(mark)
run "$POINTER" 1280 720 move $(at "photo 0" 16 16) press 272 pause 60 move $(at "photo 1" 40 40) pause 60 move $(at "photo 1" 60 60) pause 60 release 272 > /dev/null
wait_log "$m" "photos picked 2$" 3 || fail "a drag from a round mark does not pick a run"
wait_log "$m" "geometry photos-bar favourite " 3 || fail "the bar does not show"
shot 3-picked
m=$(mark); press "photos-bar favourite"
wait_log "$m" "starred 2 items" 3 || fail "Star does not star what is picked"

m=$(mark); keys tap 1 pause 200 tap 106 pause 200 tap 105
wait_log "$m" "photos picked 0$" 3 || fail "Escape does not let go of the picked photos"
m=$(mark); press "photos-tab 1"
wait_log "$m" "photos page 2 tab 1" 3 || fail "Starred does not show the starred photos"
m=$(mark); press "photos-tab 2"
wait_log "$m" "photos page 1 tab 2" 3 || fail "Videos does not show the video"
m=$(mark); press "photos-tab 3"
wait_log "$m" "photos page 2 tab 3" 3 || fail "Places does not show the two photos with a place"
wait_log "$m" "geometry photo 0 " 3 || fail "Places laid out no photos"
shot 4-places
m=$(mark); press "photo 0" 20 -14
wait_log "$m" "photos page 1 tab 0 text true" 3 || fail "a place's title does not open the place"
m=$(mark); keys tap 1
wait_log "$m" "photos page 5 tab 0 text false" 3 || fail "Escape does not clear the search"

m=$(mark); keys pause 200 tap 33 tap 18 tap 48 # "feb"
wait_log "$m" "photos page 1 tab 0 text true" 3 || fail "typing a month does not find its photo"
shot 5-search
m=$(mark); keys tap 1
wait_log "$m" "photos page 5 tab 0 text false" 3 || fail "Escape in the search does not clear it"
wait_log "$m" "geometry photos-month 2023-07" 3 || fail "the years are not at the side"
m=$(mark); press "photos-month 2023-07"
wait_log "$m" "photos month 2023-07" 3 || fail "a press on the years does not go there"
echo "pass photos_library"
