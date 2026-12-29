#!/usr/bin/env bash
# Three notifications in a row leave the center clock where it is, and each of them shows the time as well. Shots go to
# $OUT (default ./artifacts/notification-clock).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/notification-clock}
source "$(dirname "$0")/lib.sh"
mkdir -p "$OUT"
export OUT
boot_headless 1

with_noctalia '
  # The clock in the middle of the 1280 px output, and the banner in the upper right corner under the bar.
  clock="440,0 400x48" banner="860,46 420x120"
  says() { # TEXT AREA
    grim -g "$2" "$OUT/now.png" &&
      magick "$OUT/now.png" -colorspace Gray -resize 300% "$OUT/ocr.png" &&
      tesseract "$OUT/ocr.png" - --psm 11 2> /dev/null | grep -Eqi "$1"
  }
  shows_time() { says "\b$(date +%-H:%M)\b" "$1" || says "\b$(date +%H:%M)\b" "$1" || says "\b$(date +%-I:%M)\b" "$1"; }
  wait_for "the bar shows no clock" shows_time "$clock"
  for name in Alpha Bravo Charlie; do notify-send -t 3000 -a Messages "$name wrote" "Lunch at one"; sleep 0.3; done
  # The newest first, then the two that it covered.
  for name in Charlie Bravo Alpha; do
    poll_for 6 says "$name" "$banner" || { echo "FAIL: $name did not show" >&2; exit 1; }
    poll_for 2 shows_time "$banner" || { echo "FAIL: no time while $name shows" >&2; exit 1; }
    shows_time "$clock" || { echo "FAIL: the clock stepped aside for $name" >&2; exit 1; }
    says "$name" "$banner" || { echo "FAIL: the time came only after $name left" >&2; exit 1; }
    cp "$OUT/now.png" "$OUT/$name.png"
  done
'
echo "PASS; artifacts: $OUT"
