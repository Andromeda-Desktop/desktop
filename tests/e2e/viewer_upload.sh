#!/usr/bin/env bash
# Viewer: a page keeps the picture it has until the new one is on the graphics card. The graphics card is made to fail
# (gpu_faults.c, preloaded): uploads that are refused, every third one refused while the page is zoomed and turned fast,
# and a context that is lost with every picture in it. Fails when:
#   - the words on the screen go while the new picture, its tiles, the turned page or the page in the Pages view cannot
#     be uploaded, or a highlight goes with them,
#   - the page is not as it would be without the failure once uploads work again, without the user doing anything,
#   - what can never be uploaded is tried without an end, or nothing newer is shown after it,
#   - after a lost context a page or a tile of it stays away.
# Writes viewer.log and the pictures it looked at to $OUT (default ./artifacts/viewer-upload).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/viewer-upload}
source "$(dirname "$0")/lib.sh"
APP=dev.andromeda.Viewer
boot_headless 1

FAILED=0
fail() { echo "FAIL: $*"; FAILED=1; }
FILE=$RUNTIME/home/Book.pdf
LOOK=$RUNTIME/look.py
export GPU_FAULTS=$RUNTIME/gpu-faults
mkdir -p "$RUNTIME/home"
gcc -shared -fPIC -O1 -Wall -Werror -o "$RUNTIME/gpu-faults.so" "$(dirname "$0")/gpu_faults.c" -ldl

python3 -I - "$FILE" <<'PY'
import cairo, random, sys
random.seed(2)
words = "the trail leaves road at stone arch and drops to river where farmers mend walls in spring while children count boats".split()
s = cairo.PDFSurface(sys.argv[1], 612, 792)
c = cairo.Context(s)
for page in range(6):
    c.set_font_size(24); c.move_to(60, 70); c.show_text(f"Page {page + 1}")
    c.set_font_size(12)
    for line in range(40):
        c.move_to(60, 110 + 16 * line); c.show_text(" ".join(random.choice(words) for _ in range(13)))
    c.show_page()
s.finish()
PY

cat > "$LOOK" <<'PY'
# look.py ink PICTURE: blocks with letters in them.  look.py yellow PICTURE: blocks of a highlight.
# look.py same A B: exit 1 when they differ in more than a few pixels, as a soft picture does from a sharp one.
import sys
from PIL import Image, ImageChops
how, *paths = sys.argv[1:]
pictures = [Image.open(p).convert("RGB") for p in paths]
if how == "ink":
    grey = pictures[0].convert("L")
    print(sum(1 for v in ImageChops.difference(grey, ImageChops.offset(grey, 3, 0)).reduce(16).tobytes() if v >= 2))
elif how == "yellow":
    px = pictures[0].reduce(4).tobytes()
    print(sum(1 for r, g, b in zip(px[0::3], px[1::3], px[2::3]) if r - b > 50 and g - b > 35))
else:
    far = ImageChops.difference(*pictures).convert("L").point(lambda v: 255 if v > 40 else 0)
    sys.exit(far.histogram()[255] > 200)
PY

bus_info=$(dbus-daemon --config-file="$ROOT/tests/e2e/private-bus.conf" --fork --print-address=1 --print-pid=1)
BUS=$(sed -n 1p <<< "$bus_info")
BUS_PID=$(sed -n 2p <<< "$bus_info")
trap 'kill "$BUS_PID" 2> /dev/null || true; kill $(jobs -p) 2> /dev/null || true; wait 2> /dev/null; rm_runtime' EXIT
WAIT_S=10
logged() { grep -q "$1" "$OUT/viewer.log"; }
action() {
  DBUS_SESSION_BUS_ADDRESS=$BUS gdbus call --session -d "$APP" -o /dev/andromeda/Viewer -m org.freedesktop.Application.ActivateAction "$1" "[]" '{}' > /dev/null
}
keys() { run wtype "$@"; }
pointer() { run "$ROOT/compositor/build-debug/tests/pointer-client" 1280 800 "$@" > /dev/null; }
gpu() { if [[ $1 == works ]]; then rm -f "$GPU_FAULTS"; else echo "$1" > "$GPU_FAULTS"; fi; }
refused() { grep -c '^failed' "$GPU_FAULTS.log" || true; }
# The page alone: what floats over it and the bars is left out.
shot() { run "$ANDROMEDA" settle > /dev/null; run grim -g "$((X + 290)),$((Y + 70)) 780x560" "$OUT/$1.png"; }
# Once two in a row are the same.
still() {
  for _ in {1..40}; do
    shot "$1"; sleep 0.2; shot again
    cmp -s "$OUT/$1.png" "$OUT/again.png" && break
  done
  rm -f "$OUT/again.png"
}
look() { python3 -I "$LOOK" "$@"; }
# stays NAME BEFORE [WANTED]: the words are there, as in the picture BEFORE or the one it should become: a larger page shows
# fewer of them.
stays() {
  local now before other
  now=$(look ink "$OUT/$1.png"); before=$(look ink "$OUT/$2.png"); other=$(look ink "$OUT/${3:-$2}.png")
  echo "$1: $now blocks with letters, $before before"
  ((before <= other)) || before=$other
  ((now * 10 >= before * 6)) || fail "$1: the words are gone"
}
becomes() { # NAME WANTED SECONDS: the screen gets to be as in the picture WANTED by itself
  local end=$((SECONDS + $3))
  while :; do
    shot "$1"
    look same "$OUT/$1.png" "$OUT/$2.png" && { echo "$1: as it should be"; return; }
    ((SECONDS < end)) || break
    sleep 0.2
  done
  fail "$1: the page is not as it is without the failure"
}

spawn env DBUS_SESSION_BUS_ADDRESS="$BUS" ANDROMEDA_PREVIEW_HELPER="$PREVIEW_HELPER" ANDROMEDA_LOG_LEVEL=debug \
  LD_PRELOAD="$RUNTIME/gpu-faults.so" "$VIEWER" "$FILE" > "$OUT/viewer.log" 2>&1
wait_for "page 1 was not rendered" logged "shown pdf page 1"
sleep 1
read -r X Y W H < <(run "$ANDROMEDA" windows --json | jq -r "[.. | objects | select(.app_id? == \"$APP\")][0] | \"\(.x) \(.y) \(.w) \(.h)\"")
grep -q '^ok' "$GPU_FAULTS.log" || { echo "FAIL: the uploads do not go through the fault library"; exit 1; }

# refuse NAME ACTION BACK: what it looks like without a failure first; then uploads fail while it is done.
refuse() {
  local name=$1 there=$2 back=$3
  still "$name-before"
  $there; sleep 0.6; still "$name-wanted"
  $back; sleep 0.6; still "$name-before"
  gpu fail
  $there; sleep 0.7
  shot "$name-refused"
  stays "$name-refused" "$name-before" "$name-wanted"
  gpu works
  becomes "$name-after" "$name-wanted" 5
  $back; sleep 0.6
}
larger() { action view.zoom-in; }
smaller() { action view.zoom-out; }
right() { action view.turn-right; }
left() { action view.turn-left; }

refuse zoom larger smaller
refuse turn right left
for _ in {1..5}; do larger; sleep 0.3; done
pointer move $((X + 600)) $((Y + 400)) notch 1 pause 30 notch 1 pause 30 notch 1 pause 30 notch 1
sleep 0.6
still tiled
logged "tile page 1 at" || fail "the page is not enlarged enough to have tiles"
refuse tiles larger smaller

# A highlight on tiles that cannot be drawn anew.
action tool.mark; sleep 0.5
gpu fail
pointer move $((X + 420)) $((Y + 330)) press 272 pause 50 move $((X + 600)) $((Y + 330)) pause 30 move $((X + 900)) $((Y + 330)) pause 30 release 272
sleep 1
shot mark-refused
stays mark-refused tiled
(($(look yellow "$OUT/mark-refused.png") >= 30)) || fail "the highlight went with the picture that was refused"
gpu works
sleep 3.5
still mark-after
stays mark-after tiled
(($(look yellow "$OUT/mark-after.png") >= 30)) || fail "the highlight is not there once uploads work"
action tool.read; sleep 0.3

# Fast, with every third upload refused: it ends as it does without that.
fast() {
  for _ in {1..4}; do larger; sleep 0.05; right; sleep 0.05; smaller; sleep 0.05; done
  for _ in {1..3}; do larger; sleep 0.04; smaller; sleep 0.04; done
}
fast; sleep 0.6; still fast-before
fast; sleep 0.6; still fast-wanted
gpu third
fast
sleep 0.5
shot fast-during
stays fast-during fast-before
gpu works
becomes fast-after fast-wanted 6

# The graphics card is reset. Every picture went with it, so the paper is empty until the page is drawn again.
noticed() { grep -c "graphics reset detected" "$OUT/viewer.log" || true; }
before=$(noticed)
gpu reset
pointer move $((X + 500)) $((Y + 300)) pause 50 move $((X + 520)) $((Y + 310))
action edit.find; sleep 0.2; keys -k Escape
reset_seen() { (($(noticed) > before)); }
wait_for "the reset was not noticed" reset_seen
run grim -g "$((X + 290)),$((Y + 70)) 780x560" "$OUT/reset-at-once.png"
echo "reset-at-once: $(look ink "$OUT/reset-at-once.png") blocks with letters"
becomes reset-after fast-wanted 8

# The Pages view.
action view.zoom-fit; sleep 0.6
action tool.pages; sleep 1; still pages-wanted
action tool.read; sleep 1
gpu fail
action tool.pages; sleep 0.8
shot pages-refused
stays pages-refused pages-wanted
gpu works
becomes pages-after pages-wanted 5
action tool.read; sleep 0.8

# What can never be uploaded is not tried for ever, and something newer shows again.
still never-before
larger; sleep 0.6; still never-wanted; smaller; sleep 0.6
gpu fail
larger
sleep 6
tried=$(refused)
sleep 4
echo "never: $(refused) refused uploads, $tried after six seconds"
(($(refused) == tried)) || fail "never: uploads are tried without an end"
shot never-refused
stays never-refused never-before
gpu works
larger; sleep 0.5; smaller
becomes never-after never-wanted 5

((FAILED == 0)) || exit 1
echo "PASS a page keeps its picture until the new one is on the graphics card"
