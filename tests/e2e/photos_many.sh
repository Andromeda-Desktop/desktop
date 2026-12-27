#!/usr/bin/env bash
# Several photos at once in the library (docs/design/rulebook/09c-launcher-lock-cc.md 9.20). Fails when:
#   - Paste Edit shows before any photo was edited, or is not there for picked photos after a save,
#   - it does not put the light of the saved photo on every picked one, a raw file is written to, or gets no photo beside it,
#   - Ctrl+Z does not bring every photo back to the byte, and take the new one away,
#   - Smaller and Without the Place do not stay marked, or the mail gets a photo that is larger, or still has its place,
#   - with neither of them the mail does not get the photos themselves.
# Shots go to $OUT (default ./artifacts/photos-many).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/photos-many}
source "$(dirname "$0")/lib.sh"
FILES=${FILES:-$ROOT/apps/files/build/andromeda-files}
POINTER=${POINTER:-$ROOT/compositor/build-debug/tests/pointer-client}
HOME_DIR=$RUNTIME/home
PICTURES=$HOME_DIR/Pictures
LOG=$OUT/photos.log
boot_headless 1
mkdir -p "$OUT" "$HOME_DIR/.config" "$PICTURES" "$RUNTIME/bin"
printf 'XDG_PICTURES_DIR="$HOME/Pictures"\n' > "$HOME_DIR/.config/user-dirs.dirs"
fail() { echo "FAIL: $*"; exit 1; }

# Grey photos of 3000 x 2000 from one day, with a place, and a raw file that keeps such a picture. No helper develops it.
python3 -I - "$PICTURES" <<'PY'
import io, struct, sys
from PIL import Image
def picture(hour, grey):
    exif = Image.Exif()
    exif.get_ifd(0x8769)[0x9003] = f"2026:06:12 {hour:02}:00:00"
    exif.get_ifd(0x8825).update({1: "N", 2: (27.0, 43.0, 0.0), 3: "E", 4: (85.0, 19.0, 0.0)})
    exif[0x0110] = "Camera"
    out = io.BytesIO()
    Image.new("RGB", (3000, 2000), (grey, grey, grey)).save(out, "JPEG", quality=92, exif=exif)
    return out.getvalue()
for hour, grey in ((20, 60), (19, 90), (18, 120), (17, 100)):
    open(f"{sys.argv[1]}/{hour}.jpg", "wb").write(picture(hour, grey))
jpeg, date = picture(16, 110), b"2026:06:12 16:00:00\0"
def block(tags): return struct.pack("<H", len(tags)) + b"".join(struct.pack("<HHII", *t) for t in tags) + b"\0" * 4
data = b"II*\0" + struct.pack("<I", 8) + block([(0x0201, 4, 1, 400), (0x0202, 4, 1, len(jpeg)), (0x8769, 4, 1, 200)])
data = data.ljust(200, b"\0") + block([(0x9003, 2, len(date), 300)])
open(f"{sys.argv[1]}/16.NEF", "wb").write((data.ljust(300, b"\0") + date).ljust(400, b"\0") + jpeg)
PY
sums() { (cd "$PICTURES" && sha256sum ./*); }
BEFORE=$(sums)
# What mail apps are started with.
printf '#!/bin/sh\nprintf "%%s\\n" "$@" > "%s/mail"\n' "$RUNTIME" > "$RUNTIME/bin/xdg-email"
chmod +x "$RUNTIME/bin/xdg-email"

bus_info=$(dbus-daemon --config-file="$ROOT/tests/e2e/private-bus.conf" --fork --print-address=1 --print-pid=1)
BUS=$(sed -n 1p <<< "$bus_info")
BUS_PID=$(sed -n 2p <<< "$bus_info")
trap 'kill "$BUS_PID" 2> /dev/null || true; kill $(jobs -p) 2> /dev/null || true; wait 2> /dev/null; rm_runtime' EXIT
spawn env PATH="$RUNTIME/bin:$PATH" DBUS_SESSION_BUS_ADDRESS="$BUS" HOME="$HOME_DIR" XDG_STATE_HOME="$HOME_DIR/.local/state" \
  XDG_CONFIG_HOME="$HOME_DIR/.config" XDG_DATA_HOME="$HOME_DIR/.local/share" XDG_CACHE_HOME="$HOME_DIR/.cache" LC_ALL=C.UTF-8 \
  ANDROMEDA_LOG_LEVEL=debug DESK_FILES_GEOMETRY=1 ANDROMEDA_PHOTO_PARTS=/nonexistent ANDROMEDA_RAW=/nonexistent \
  "$FILES" --action=gallery > "$LOG" 2>&1
APP=$!
mark() { wc -l < "$LOG"; }
keys() { run "$POINTER" 1280 720 keyboard-only "$@" > /dev/null; }
settle() { run "$ANDROMEDA" settle > /dev/null; }
press() { # GEOMETRY DX DY
  local x y
  read -r x y <<< "$(grep -E "geometry $1 " "$LOG" | tail -n 1 | sed "s/.*geometry $1 //" | awk '{print $1, $2}')"
  [[ -n $x ]] || fail "no geometry for $1"
  run "$POINTER" 1280 720 move "$(($(jq .x <<< "$w") + x + ${2:-0}))" "$(($(jq .y <<< "$w") + y + ${3:-0}))" pause 60 click 272 > /dev/null
}
wait_log 0 "photos page 5 " 15 || fail "the library does not show"
settle
w=$(run "$ANDROMEDA" windows --json | jq -c '[.. | objects | select((.app_id? // "") | startswith("dev.andromeda."))][0]')

m=$(mark); press "photo 1" 16 16
wait_log "$m" "photos picked 1" || fail "a round mark picks nothing"
settle
tail -n "+$m" "$LOG" | grep -q "geometry photos-bar paste" && fail "Paste Edit shows with nothing to paste"
m=$(mark); keys tap 1                         # Escape
wait_log "$m" "photos picked 0" || fail "Escape does not clear the selection"

# A lighter first photo, then the same on three others and the raw file.
m=$(mark); press "photo 0" 60 60
wait_log "$m" "view gallery" || fail "a press does not open the photo"
settle
m=$(mark); keys tap 18                        # E
wait_log "$m" "photo edit ready 3000x2000 edited 0" 10 || fail "E did not open the editor"
wait_log "$m" "geometry photo-edit brightness " || fail "there is no Brightness"
settle
read -r x y <<< "$(grep "geometry photo-edit brightness " "$LOG" | tail -n 1 | awk '{print $(NF-1), $NF}')"
x=$(($(jq .x <<< "$w") + x)); y=$(($(jq .y <<< "$w") + y))
m=$(mark)
run "$POINTER" 1280 720 move "$x" "$y" press 272 pause 30 move $((x + 30)) "$y" pause 30 move $((x + 60)) "$y" pause 30 release 272 > /dev/null
wait_log "$m" "photo edit .* light 0.[1-9]" || fail "Brightness does not follow the drag"
settle
m=$(mark); keys mod control tap 31 mod none   # Ctrl+S
wait_log "$m" "photo edit saved .* original 1" 15 || fail "Ctrl+S did not save"
settle
m=$(mark); keys tap 1
wait_log "$m" "geometry photo 0 " || fail "Escape does not come back to the page"
settle
EDITED=$(sums)
from=$(mark)
for i in 1 2 3 4; do
  m=$(mark); press "photo $i" 16 16
  wait_log "$m" "photos picked $i" || fail "photo $i is not picked"
  settle
done
wait_log "$from" "geometry photos-bar paste" || fail "Paste Edit is not in the bar"
shot 1-picked
m=$(mark); press "photos-bar paste"
wait_log "$m" "edit pasted on 4 failed 0" 40 || fail "the edit is not on all four"
settle
shot 2-pasted
python3 -I - "$PICTURES" <<'PY' || fail "a photo is not as light as it should be"
import sys
from PIL import Image
ok = True
for name, was in (("19.jpg", 90), ("18.jpg", 120), ("17.jpg", 100), ("16.jpg", 110)):
    now = Image.open(f"{sys.argv[1]}/{name}").convert("L").getpixel((1500, 1000))
    print(name, was, "->", now)
    ok = ok and now > was + 8
sys.exit(not ok)
PY
[[ $(cd "$PICTURES" && sha256sum ./16.NEF) == "$(grep NEF <<< "$BEFORE")" ]] || fail "the raw file changed"
m=$(mark); keys mod control tap 44 mod none  # Ctrl+Z
wait_log "$m" "paste taken back, failed 0" 40 || fail "Undo does not take it back"
[[ $(sums) == "$EDITED" ]] || fail "Undo left something behind"

# The ways to send: two marks, then the mail. The menu opens with no row lit, wherever the pointer was on it the last time.
send() { m=$(mark); press "photos-bar share"; wait_log "$m" "photos action share" || fail "Send does not answer"; settle; }
send
read -r x y <<< "$(grep "geometry photos-bar share " "$LOG" | tail -n 1 | awk '{print $(NF-1), $NF}')"
run "$POINTER" 1280 720 move "$(($(jq .x <<< "$w") + x))" "$(($(jq .y <<< "$w") + y - 150))" > /dev/null
keys tap 1
settle
send
keys tap 108 tap 108 tap 108 tap 28           # Email, Save Copies, Smaller
wait_log "$m" "send as smaller 1 place 1" || fail "Smaller does not take the mark"
settle
shot 3-smaller
keys tap 108 tap 108 tap 108 tap 108 tap 28
wait_log "$m" "send as smaller 1 place 0" || fail "Without the Place does not take the mark"
settle
shot 4-no-place
keys tap 108 tap 28
wait_log "$m" "copies made 4 failed 0" 20 || fail "the copies are not made"
WAIT_S=5 wait_for "no mail was started" test -s "$RUNTIME/mail"
python3 -I - "$RUNTIME/mail" "$HOME_DIR/.cache" <<'PY' || fail "the mail gets the wrong photos"
import sys
from PIL import Image
files = [l for l in open(sys.argv[1]).read().splitlines() if l != "--attach"]
print(files)
ok = len(files) == 4 and all(f.startswith(sys.argv[2]) for f in files) and sorted(f.rsplit("/")[-1] for f in files) == ["16.jpg", "17.jpg", "18.jpg", "19.jpg"]
for f in files:
    i = Image.open(f)
    exif = i.getexif()
    ok = ok and max(i.size) == 2048 and not exif.get_ifd(0x8825) and exif.get_ifd(0x8769).get(0x9003, "").startswith("2026:06:12")
sys.exit(not ok)
PY
rm "$RUNTIME/mail"
send; keys tap 108 tap 108 tap 108 tap 28; wait_log "$m" "send as smaller 0 place 0" || fail "Smaller does not let go of the mark"
settle; keys tap 108 tap 108 tap 108 tap 108 tap 28; wait_log "$m" "send as smaller 0 place 1" || fail "the place does not come back"
settle; keys tap 108 tap 28
WAIT_S=5 wait_for "no mail was started" test -s "$RUNTIME/mail"
[[ $(grep -c "^$PICTURES/" "$RUNTIME/mail") == 4 ]] || fail "the photos themselves do not go out"
[[ $(sums) == "$EDITED" ]] || fail "sending changed a photo"
kill -0 "$APP" || fail "the app died"
echo "pass photos_many"
