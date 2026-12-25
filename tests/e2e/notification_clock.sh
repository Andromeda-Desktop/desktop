#!/usr/bin/env bash
# Three notifications in a row take the place of the center clock for a while: each of them shows the time, so the
# clock stays in sight. Shots go to $OUT (default ./artifacts/notification-clock).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/notification-clock}
source "$(dirname "$0")/lib.sh"
mkdir -p "$OUT"
export OUT
boot_headless 1

with_noctalia '
  says() {
    grim -g "440,0 400x120" "$OUT/now.png" &&
      magick "$OUT/now.png" -colorspace Gray -resize 300% "$OUT/ocr.png" &&
      tesseract "$OUT/ocr.png" - --psm 11 2> /dev/null | grep -Eqi "$1"
  }
  shows_time() { says "\b$(date +%-H:%M)\b" || says "\b$(date +%H:%M)\b" || says "\b$(date +%-I:%M)\b"; }
  wait_for "the bar shows no clock" shows_time
  for name in Alpha Bravo Charlie; do notify-send -t 3000 -a Messages "$name wrote" "Lunch at one"; sleep 0.3; done
  # The newest first, then the two that it covered.
  for name in Charlie Bravo Alpha; do
    poll_for 6 says "$name" || { echo "FAIL: $name did not show" >&2; exit 1; }
    poll_for 2 shows_time || { echo "FAIL: no time while $name shows" >&2; exit 1; }
    says "$name" || { echo "FAIL: the time came only after $name left" >&2; exit 1; }
    cp "$OUT/now.png" "$OUT/$name.png"
  done
'
echo "PASS; artifacts: $OUT"
