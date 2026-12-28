#!/usr/bin/env bash
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/photos-second-window}
source "$(dirname "$0")/lib.sh"
FILES=${FILES:-$ROOT/apps/files/build/andromeda-files}
HOME_DIR=$RUNTIME/home
boot_headless 1
mkdir -p "$OUT" "$HOME_DIR"/{Pictures,More,Third,Videos}
fail() { echo "FAIL: $*"; exit 1; }
python3 -I - "$HOME_DIR" <<'PY'
import random, struct, sys, zlib
root = sys.argv[1]
w, h = 3200, 2400
chunk = lambda k, d: struct.pack(">I", len(d)) + k + d + struct.pack(">I", zlib.crc32(k + d))
head = b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0))
n = 0
for folder in ("Pictures", "More", "Third"):
    for i in range(19):
        n += 1
        rnd = random.Random(n)
        noise = bytes(rnd.randrange(256) for _ in range(w * 3))
        a = (n * 37 % 256, n * 91 % 256, n * 53 % 256)
        rows = []
        for y in range(h):
            t = y / (h - 1)
            rows.append(b"\0" + (noise if y % 8 == 0 else bytes(int(a[c] * (1 - t) + (255 - a[c]) * t) for c in range(3)) * w))
        with open(f"{root}/{folder}/IMG_{i:02d}.png", "wb") as f:
            f.write(head + chunk(b"IDAT", zlib.compress(b"".join(rows), 1)) + chunk(b"IEND", b""))
PY
for i in 1 2 3 4 5 6 7 8; do
  ffmpeg -loglevel error -f lavfi -i "testsrc2=size=320x180:rate=10:duration=1" -c:v libx264 -pix_fmt yuv420p "$HOME_DIR/Videos/clip_$i.mp4"
done
bus_info=$(dbus-daemon --config-file="$ROOT/tests/e2e/private-bus.conf" --fork --print-address=1 --print-pid=1)
BUS=$(sed -n 1p <<< "$bus_info")
BUS_PID=$(sed -n 2p <<< "$bus_info")
trap 'kill "$BUS_PID" 2> /dev/null || true; kill $(jobs -p) 2> /dev/null || true; wait 2> /dev/null; rm_runtime' EXIT
app() {
  run env DBUS_SESSION_BUS_ADDRESS="$BUS" HOME="$HOME_DIR" XDG_STATE_HOME="$HOME_DIR/.local/state" \
    XDG_CONFIG_HOME="$HOME_DIR/.config" XDG_CACHE_HOME="$HOME_DIR/.cache" LC_ALL=C.UTF-8 ANDROMEDA_LOG_LEVEL=debug \
    "$FILES" "$@"
}
LOG=$OUT/files.log
mark() { wc -l < "$LOG"; }
app "$HOME_DIR" > "$LOG" 2>&1 &
wait_log 0 "first frame at" 10 || fail "no first frame"
wait_log 0 "listed [0-9]+ in" 10 || fail "the folder did not list"
nproc

open() { # name photo
  local m t0; m=$(mark); t0=$(date +%s%3N)
  app --action=gallery "$2" > /dev/null 2>&1 || fail "$1 did not forward"
  wait_log "$m" "gallery [0-9]+ of " 10 || echo "$1: NO gallery line"
  sleep 0.4; run grim "$OUT/$1-early.png" || true
  if wait_log "$m" "gallery photo full size" 40; then echo "$1: full after $(($(date +%s%3N) - t0)) ms"; else echo "$1: NO full size in 40 s"; fi
  tail -n +"$((m + 1))" "$LOG" | grep -E "gallery photo (shown|full)" | sed "s/^/$1: /" || true
  sleep 2; run grim "$OUT/$1-late.png" || true
}
open 1-first "$HOME_DIR/Pictures/IMG_02.png"
open 2-second-same-folder "$HOME_DIR/Pictures/IMG_15.png"
open 3-second-other-folder "$HOME_DIR/More/IMG_15.png"
pids=()
for _ in $(seq $(($(nproc) * 2))); do sh -c 'while :; do :; done' & pids+=($!); done
rm -rf "$HOME_DIR/.cache/andromeda/shell/thumbnails"
open 4-busy-cpu "$HOME_DIR/Third/IMG_02.png"
kill "${pids[@]}" || true
run env DBUS_SESSION_BUS_ADDRESS="$BUS" python3 "$ROOT/tests/e2e/mock_thumbnailer.py" > "$OUT/thumbnailer.log" 2>&1 &
wait_for "no stand-in" grep -q ready "$OUT/thumbnailer.log"
app "$HOME_DIR/Videos" > /dev/null 2>&1 || true
wait_for "Files asked for no video" grep -q queued "$OUT/thumbnailer.log"
sleep 1; cat "$OUT/thumbnailer.log"
open 5-busy-thumbnailer "$HOME_DIR/Third/IMG_15.png"
cat "$OUT/thumbnailer.log"
echo "=== log"; grep -E "THUMBDIAG|gallery|thumbnails uploaded" "$LOG" | tail -n 400
exit 1
