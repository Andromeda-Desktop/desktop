#!/usr/bin/env bash
# Photos shows the photos of the whole computer, from the file index, with nothing to set up (rulebook 9.20).
# Fails when:
#   - it waits for an index that is not there, or needs a new start once there is one,
#   - a photo or a video that a camera took is missing: in Downloads, in the home folder, in an old phone's folder or on a
#     second drive,
#   - a wallpaper, a screenshot, a small picture from the web, a picture shop's photo, what a chat app received, the
#     pictures of a project or a game, a film, a hidden picture or one in the trash is there, or a copy is there twice,
#   - a photo that comes to Downloads or into a new folder needs more than a few seconds, or one that is deleted stays,
#   - the photos of a drive stay when it is gone, or are read again when it is back,
#   - what was found goes away with the index.
# Writes the logs and the picture 1-found.png to $OUT (default ./artifacts/photos-finds).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/photos-finds}
source "$(dirname "$0")/lib.sh"
FILES=${FILES:-$ROOT/apps/files/build/andromeda-files}
INDEX=${INDEX:-$ROOT/indexer/build/andromeda-index}
HOME_DIR=$RUNTIME/home
DRIVE="$RUNTIME/Blue Card"
boot_headless 1
mkdir -p "$OUT" "$HOME_DIR/.config" "$DRIVE"
printf 'XDG_PICTURES_DIR="$HOME/Pictures"\nXDG_VIDEOS_DIR="$HOME/Videos"\nXDG_DOWNLOAD_DIR="$HOME/Downloads"\n' > "$HOME_DIR/.config/user-dirs.dirs"
fail() { echo "FAIL: $*"; exit 1; }

# picture FILE [WIDTH [CAMERA DATE]]: a JPEG or PNG, with a camera and a date in it when they are given.
picture() {
  mkdir -p "$(dirname "$1")"
  python3 -I - "$@" <<'PY'
import sys
from PIL import Image
path, width, *told = sys.argv[1:] + ["1200"] * (len(sys.argv) < 3)
width, seed = int(width), sum(map(ord, path))
image = Image.merge("RGB", (Image.linear_gradient("L"), Image.linear_gradient("L").rotate(90), Image.new("L", (256, 256), seed % 256)))
exif = Image.Exif()
if told:
    exif[0x0110] = told[0]
    exif.get_ifd(0x8769)[0x9003] = told[1]
image.resize((width, width * 3 // 4)).save(path, exif=exif)
PY
}
film() { mkdir -p "$(dirname "$1")"; ffmpeg -y -loglevel error -f lavfi -i "testsrc2=s=320x180:r=10:d=2" -c:v libx264 -preset ultrafast "$1"; }
picture "$HOME_DIR/Pictures/anything.png" 200
picture "$HOME_DIR/Pictures/lake.jpg" 1200 "Pixel 9" "2026:06:12 10:00:00"
# Photos and a video elsewhere: 6 on the computer, 2 on the drive.
picture "$HOME_DIR/Downloads/from mina.jpg" 1200 "Pixel 9" "2026:06:12 09:00:00"
picture "$HOME_DIR/Downloads/WhatsApp Image 2026-06-11 at 10.11.12.jpeg"
picture "$HOME_DIR/Old laptop/D/2014/DSC01234.JPG"
picture "$HOME_DIR/Phone/DCIM/Camera/20250512_101112.jpg"
picture "$HOME_DIR/Desktop/visit/a.jpg" 1200 "Canon EOS R6" "2026:06:10 09:00:00"
film "$HOME_DIR/Videos/VID_20250512_101500.mp4"
picture "$DRIVE/DCIM/100CANON/_MG_0001.JPG" 1200 "Canon EOS R6" "2026:06:09 09:00:00"
picture "$DRIVE/DCIM/100CANON/_MG_0002.JPG" 1200 "Canon EOS R6" "2026:06:09 09:01:00"
# None.
mkdir -p "$DRIVE/backup"
cp -p "$HOME_DIR/Pictures/lake.jpg" "$DRIVE/backup/lake.jpg" # a second copy
picture "$HOME_DIR/Downloads/meme.jpg" 700
picture "$HOME_DIR/Downloads/IMG_1234.jpg" 320
picture "$HOME_DIR/Downloads/mina-rai-unsplash.jpg" 1200 "Canon EOS R6" "2026:06:12 09:00:00"
picture "$HOME_DIR/Desktop/Screenshot From 2026-06-12 10-00-00.png"
picture "$HOME_DIR/Phone/DCIM/Screenshots/Screenshot_20250512-101112.jpg"
picture "$HOME_DIR/Phone/WhatsApp/Media/WhatsApp Images/IMG-20250512-WA0003.jpg"
picture "$HOME_DIR/Wallpapers/hills.jpg" 1200 "Canon EOS R6" "2026:06:12 09:00:00"
picture "$HOME_DIR/Projects/shop/img/IMG_0001.jpg" 1200 "Canon EOS R6" "2026:06:12 09:00:00"
echo '{}' > "$HOME_DIR/Projects/shop/package.json"
picture "$HOME_DIR/.cache/x/IMG_0002.jpg" 1200 "Canon EOS R6" "2026:06:12 09:00:00"
picture "$HOME_DIR/.local/share/Trash/files/IMG_0003.jpg" 1200 "Canon EOS R6" "2026:06:12 09:00:00"
film "$HOME_DIR/Videos/Ferry (2019).mkv"

bus_info=$(dbus-daemon --config-file="$ROOT/tests/e2e/private-bus.conf" --fork --print-address=1 --print-pid=1)
BUS=$(sed -n 1p <<< "$bus_info")
BUS_PID=$(sed -n 2p <<< "$bus_info")
trap 'kill "$BUS_PID" 2> /dev/null || true; kill $(jobs -p) 2> /dev/null || true; wait 2> /dev/null; rm_runtime' EXIT
LOG=$OUT/photos.log
mark() { wc -l < "$LOG"; }
INDEX_PID=
start_index() { # roots...
  env XDG_RUNTIME_DIR="$RUNTIME" HOME="$HOME_DIR" XDG_CONFIG_HOME="$HOME_DIR/.config" XDG_STATE_HOME="$HOME_DIR/.local/state" \
    "$INDEX" serve "$@" > "$OUT/index.log" 2>&1 &
  INDEX_PID=$!
}
stop_index() { kill "$INDEX_PID"; wait "$INDEX_PID" 2> /dev/null || true; }
shows() { # MARK IMAGES VIDEOS WHAT
  wait_log "$1" "photos: $2 images, $3 videos" 15 || fail "$4: $(grep -oE 'photos: [0-9]+ images, [0-9]+ videos' "$LOG" | tail -n 1), not $2 and $3"
}

run env DBUS_SESSION_BUS_ADDRESS="$BUS" HOME="$HOME_DIR" XDG_CONFIG_HOME="$HOME_DIR/.config" XDG_STATE_HOME="$HOME_DIR/.local/state" \
  XDG_CACHE_HOME="$HOME_DIR/.cache" XDG_DATA_HOME="$HOME_DIR/.local/share" LC_ALL=C.UTF-8 ANDROMEDA_LOG_LEVEL=debug \
  "$FILES" --action=gallery > "$LOG" 2>&1 &
wait_log 0 "first frame at" 10 || fail "the window drew no first frame"
shows 0 2 0 "without an index the Pictures folder is not listed"

# It tries again by itself.
m=$(mark); start_index "$HOME_DIR" "$DRIVE"
shows "$m" 9 1 "the photos elsewhere"
run "$ANDROMEDA" settle > /dev/null
shot 1-found
echo "found: 7 photos and a video elsewhere, none of the 12 others"

m=$(mark); picture "$RUNTIME/new.jpg" 1200 "Pixel 9" "2026:06:13 09:00:00"; mv "$RUNTIME/new.jpg" "$HOME_DIR/Downloads/new.jpg"
shows "$m" 10 1 "one that came to Downloads"
m=$(mark); picture "$HOME_DIR/Pictures/Trip/Day 1/first.jpg" 1200 "Pixel 9" "2026:06:14 09:00:00"
shows "$m" 11 1 "one that came with a new folder"
m=$(mark); rm -r "$HOME_DIR/Downloads/new.jpg" "$HOME_DIR/Pictures/Trip"
shows "$m" 9 1 "two that were deleted"

# The index goes away: what was found stays. It comes back without the drive, then with it.
m=$(mark); stop_index; sleep 1
! tail -n "+$((m + 1))" "$LOG" | grep -q "photos: " || fail "the photos went with the index"
start_index "$HOME_DIR"
shows "$m" 7 1 "with the drive gone"
m=$(mark); stop_index; start_index "$HOME_DIR" "$DRIVE"
shows "$m" 9 1 "with the drive back"
wait_log "$m" "photos and videos in .* elsewhere, 0 opened" || fail "the photos of the drive were read again"
echo "pass photos_finds"
