#!/usr/bin/env bash
# A burst of notifications: the newest shows with the edges of the two before it behind it, and as each ends the one
# before it comes back with its own time, so none of the three is lost. A fourth would send the oldest to the
# notification center only. Every step waits on what the banner says. Shots go to $OUT (default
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
  notify-send -t 8000 -a Messages "Alpha arrived" "the first of three"
  notify-send -t 8000 -a Calendar "Bravo arrived" "the second of three"
  notify-send -t 8000 -a Files "Charlie arrived" "the third of three"
  poll_for 7 says charlie || fail "the newest notification did not show"
  sleep 0.4
  grim -g "$corner" "$OUT/1-newest.png"
  poll_for 12 says bravo || fail "the notification before it did not come back"
  sleep 0.4
  grim -g "$corner" "$OUT/2-second.png"
  poll_for 12 says alpha || fail "the oldest notification was lost"
  sleep 0.4
  grim -g "$corner" "$OUT/3-oldest.png"
  cleared() { ! says arrived; }
  poll_for 14 cleared || fail "the last banner did not leave"
  echo PASS
'
