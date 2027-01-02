#!/usr/bin/env bash
# A burst of notifications: the first shows with the edges of the two after it behind it, and as each ends the next one
# shows for its own time, once. Every step waits on what the banner says. Shots go to $OUT (default
# ./artifacts/notification-stack).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/notification-stack}
source "$(dirname "$0")/lib.sh"
mkdir -p "$OUT"
export OUT
boot_headless 1

with_noctalia '
  fail() {
    echo "FAIL: $*; the screen says: $(tesseract "$OUT/ocr.png" - --psm 6 2> /dev/null | tr -s "\n" " ")" >&2
    exit 1
  }
  # The upper right corner of the 1280 px output, under the bar: OCR reads the banner there.
  corner="860,46 420x170"
  says() {
    grim -g "$corner" "$OUT/now.png" &&
      magick "$OUT/now.png" -colorspace Gray -resize 300% "$OUT/ocr.png" &&
      tesseract "$OUT/ocr.png" - --psm 6 2> /dev/null | grep -qi "$1"
  }
  notify-send -t 8000 -a Messages -c im.received "Alpha arrived" "the first of three"
  notify-send -t 8000 -a Calendar -c event "Bravo arrived" "the second of three"
  notify-send -t 8000 -a Files -c device.warning "Charlie arrived" "the third of three"
  poll_for 7 says alpha || fail "the first notification did not show"
  sleep 0.4
  grim -g "$corner" "$OUT/1-first.png"
  poll_for 12 says bravo || fail "the second notification did not follow"
  sleep 0.4
  grim -g "$corner" "$OUT/2-second.png"
  poll_for 12 says charlie || fail "the third notification did not follow"
  sleep 0.4
  grim -g "$corner" "$OUT/3-third.png"
  cleared() { ! says arrived; }
  poll_for 14 cleared || fail "the last banner did not leave"
  echo PASS
'
