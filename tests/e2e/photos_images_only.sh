#!/usr/bin/env bash
# TEMP diagnosis: no video anywhere. Times and pictures of a photo opened beside a Photos window.
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/photos-images-only}
source "$(dirname "$0")/lib.sh"
FILES=${FILES:-$ROOT/apps/files/build/andromeda-files}
HOME_DIR=$RUNTIME/home
boot_headless 1
mkdir -p "$OUT" "$HOME_DIR/.config" "$HOME_DIR"/{Pictures,Other,Third,Fourth}
printf 'XDG_PICTURES_DIR="$HOME/Pictures"\n' > "$HOME_DIR/.config/user-dirs.dirs"
fail() { echo "FAIL: $*"; exit 1; }
python3 -I - "$HOME_DIR" <<'PY'
import random, struct, sys, zlib
root = sys.argv[1]
w, h = 6000, 4000
chunk = lambda k, d: struct.pack(">I", len(d)) + k + d + struct.pack(">I", zlib.crc32(k + d))
head = b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0))
for f in ("Pictures", "Other", "Third", "Fourth"):
    for n in range(19):
        # bright red in the top half, bright green below, so a blank stage is easy to tell
        row = [b"\1" + bytes([250, n, 40]) + b"\0" * (w * 3 - 3), b"\1" + bytes([40, 250, n]) + b"\0" * (w * 3 - 3)]
        c = zlib.compressobj(1)
        data = b"".join(c.compress(row[y * 2 // h]) for y in range(h)) + c.flush()
        open(f"{root}/{f}/IMG_{n:02d}.png", "wb").write(head + chunk(b"IDAT", data) + chunk(b"IEND", b""))
PY
bus_info=$(dbus-daemon --config-file="$ROOT/tests/e2e/private-bus.conf" --fork --print-address=1 --print-pid=1)
BUS=$(sed -n 1p <<< "$bus_info")
BUS_PID=$(sed -n 2p <<< "$bus_info")
trap 'kill "$BUS_PID" 2> /dev/null || true; kill $(jobs -p) 2> /dev/null || true; wait 2> /dev/null; rm_runtime' EXIT
files() {
  run env DBUS_SESSION_BUS_ADDRESS="$BUS" HOME="$HOME_DIR" XDG_STATE_HOME="$HOME_DIR/.local/state" \
    XDG_CONFIG_HOME="$HOME_DIR/.config" XDG_CACHE_HOME="$HOME_DIR/.cache" LC_ALL=C.UTF-8 ANDROMEDA_LOG_LEVEL=debug "$FILES" "$@"
}
LOG=$OUT/files.log
mark() { wc -l < "$LOG"; }
picture() { # NAME: the share of red or green pixels on screen, and a small copy in the log
  run grim "$OUT/$1.png"
  echo "$1: coloured $(magick "$OUT/$1.png" -resize 320x180! txt:- | awk -F'[(,)]' 'NR > 1 { n++; if (($2 > 150 && $3 < 110) || ($3 > 150 && $2 < 110)) c++ } END { printf "%.0f %%", 100 * c / n }')"
  echo "PIC $1 $(magick "$OUT/$1.png" -resize 480x -quality 50 jpg:- | base64 -w0)"
}
open() { # NAME [PHOTO]
  local m t0; m=$(mark); t0=$(date +%s%3N)
  files --action=gallery ${2:+"$2"} > /dev/null 2>&1 || fail "$1 did not forward"
  [[ -n ${2:-} ]] || return 0
  wait_log "$m" "gallery photo shown" 30 && echo "$1: something after $(($(date +%s%3N) - t0)) ms"
  sleep 0.1; picture "$1-shown"
  wait_log "$m" "gallery photo full size" 40 && echo "$1: full after $(($(date +%s%3N) - t0)) ms"
  sleep 1; picture "$1-full"
}
files --action=gallery "$HOME_DIR/Pictures/IMG_02.png" > "$LOG" 2>&1 &
wait_log 0 "gallery photo full size" 40 || fail "no first photo"
sleep 1; picture 0-first
run "$ANDROMEDA" windows --json | jq -c '[.. | objects | select(.app_id?) | {app_id, x, y, w, h}]'
open 1-same-folder "$HOME_DIR/Pictures/IMG_05.png"
sleep 38
open 2-after-rest-same-folder "$HOME_DIR/Pictures/IMG_15.png"
sleep 38
open 3-after-rest-other-folder "$HOME_DIR/Other/IMG_15.png"
rm -rf "$HOME_DIR/.cache/andromeda/shell/thumbnails"
open 4-library
sleep 0.5
open 4-behind-library "$HOME_DIR/Third/IMG_15.png"
pids=()
for _ in $(seq $(($(nproc) * 3))); do sh -c 'while :; do :; done' & pids+=($!); done
rm -rf "$HOME_DIR/.cache/andromeda/shell/thumbnails"
open 5-busy "$HOME_DIR/Fourth/IMG_15.png"
kill "${pids[@]}" || true
run "$ANDROMEDA" windows --json | jq -c '[.. | objects | select(.app_id?) | {app_id, x, y, w, h}]'
grep -E "WRN|ERR|slow|took [0-9]{3,}" "$LOG" | tail -n 40 || true
