#!/usr/bin/env bash
# A photo opened while other windows of the same Files process are at work. Every window takes its pictures from one
# ThumbnailService. Fails when:
#   - a photo opened beside an open Photos window does not show at full size within 5 s,
#   - a photo opened while the videos of a Files window wait for a thumbnailer that does not answer (10 s each) does
#     not show at full size within 5 s.
# Shots go to $OUT (default ./artifacts/photos-second-window).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/photos-second-window}
source "$(dirname "$0")/lib.sh"
FILES=${FILES:-$ROOT/apps/files/build/andromeda-files}
HOME_DIR=$RUNTIME/home
boot_headless 1
mkdir -p "$OUT" "$HOME_DIR"/{First,Second,Videos}
fail() { echo "FAIL: $*"; exit 1; }

# 8 photos in each folder, every one its own gradient, larger than the stage.
python3 -I - "$HOME_DIR" <<'PY'
import struct, sys, zlib
root = sys.argv[1]
w, h = 2400, 1600
chunk = lambda k, d: struct.pack(">I", len(d)) + k + d + struct.pack(">I", zlib.crc32(k + d))
head = b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0))
for n in range(16):
    a = (n * 37 % 256, n * 91 % 256, n * 53 % 256)
    rows = [b"\0" + bytes(int(a[c] * (1 - y / (h - 1)) + (255 - a[c]) * y / (h - 1)) for c in range(3)) * w for y in range(h)]
    with open(f"{root}/{'First' if n < 8 else 'Second'}/IMG_{n % 8}.png", "wb") as f:
        f.write(head + chunk(b"IDAT", zlib.compress(b"".join(rows), 1)) + chunk(b"IEND", b""))
PY
for i in 1 2 3 4 5 6; do
  ffmpeg -loglevel error -f lavfi -i testsrc2=size=320x180:rate=10:duration=1 -c:v libx264 -pix_fmt yuv420p "$HOME_DIR/Videos/clip_$i.mp4"
done

bus_info=$(dbus-daemon --config-file="$ROOT/tests/e2e/private-bus.conf" --fork --print-address=1 --print-pid=1)
BUS=$(sed -n 1p <<< "$bus_info")
BUS_PID=$(sed -n 2p <<< "$bus_info")
trap 'kill "$BUS_PID" 2> /dev/null || true; kill $(jobs -p) 2> /dev/null || true; wait 2> /dev/null; rm_runtime' EXIT
run env DBUS_SESSION_BUS_ADDRESS="$BUS" python3 "$ROOT/tests/e2e/mock_thumbnailer.py" > "$OUT/thumbnailer.log" 2>&1 &
wait_for "the stand-in thumbnailer did not start" grep -q ready "$OUT/thumbnailer.log"

files() {
  run env DBUS_SESSION_BUS_ADDRESS="$BUS" HOME="$HOME_DIR" XDG_STATE_HOME="$HOME_DIR/.local/state" \
    XDG_CONFIG_HOME="$HOME_DIR/.config" XDG_CACHE_HOME="$HOME_DIR/.cache" LC_ALL=C.UTF-8 ANDROMEDA_LOG_LEVEL=debug "$FILES" "$@"
}
LOG=$OUT/files.log
mark() { wc -l < "$LOG"; }
open_photo() { # NAME PHOTO: a window of its own, as the Photos desktop entry opens it
  local m
  m=$(mark)
  files --action=gallery "$2" > /dev/null 2>&1 || fail "$1: the Photos launch did not forward"
  wait_log "$m" "gallery [0-9]+ of 8" 10 || fail "$1: the Gallery did not open the photo"
  wait_log "$m" "gallery photo full size" 5 || { shot "$1-blank"; fail "$1: the photo is still blank after 5 s"; }
  echo "$1: $(tail -n +"$((m + 1))" "$LOG" | grep -oE "gallery photo full size in [0-9.]+ ms" | head -n 1)"
  shot "$1"
}

files "$HOME_DIR/First" > "$LOG" 2>&1 &
wait_log 0 "first frame at" 10 || fail "the window drew no first frame"
wait_log 0 "listed [0-9]+ in" 10 || fail "the folder did not list"
open_photo 1-first "$HOME_DIR/First/IMG_2.png"
open_photo 2-beside-photos "$HOME_DIR/First/IMG_6.png"

files "$HOME_DIR/Videos" > /dev/null 2>&1 || fail "the Videos window did not forward"
wait_for "Files asked for no video thumbnail" grep -q "^queued" "$OUT/thumbnailer.log"
open_photo 3-behind-videos "$HOME_DIR/Second/IMG_4.png"
echo "pass photos_second_window"
