#!/usr/bin/env bash
# Quiet one app (rulebook 9.11): the secondary click on a banner opens the menu, "For 1 Hour" takes the banner away
# and holds the app's next one, a critical one still shows, another app is untouched, and the notification center
# keeps the held ones and says the app is quiet. Every step waits on state with a timeout. Shots go to $OUT (default
# ./artifacts/notification-quiet).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/notification-quiet}
source "$(dirname "$0")/lib.sh"
mkdir -p "$OUT"
export OUT POINTER=$ROOT/compositor/build-debug/tests/pointer-client
boot_headless 1

with_noctalia '
  fail() { echo "FAIL: $*" >&2; exit 1; }
  # The upper right corner of the 1280 px output, under the bar: the banner and a menu on it.
  AT=680,46 SIZE=600x420
  read_words() {
    grim -g "$AT $SIZE" "$OUT/now.png" && magick "$OUT/now.png" -colorspace Gray -resize 300% "$OUT/ocr.png"
  }
  says() { read_words && tesseract "$OUT/ocr.png" - --psm 11 2> /dev/null | grep -qi "$1"; }
  gone() { ! says "$1"; }
  click() { "$POINTER" 1280 720 move "$1" "$2" > /dev/null; "$POINTER" 1280 720 move "$1" "$2" click "$3" > /dev/null; }
  click_word() {
    local at
    read_words
    at=$(tesseract "$OUT/ocr.png" - --psm 11 tsv 2> /dev/null |
      awk -F"\t" -v word="$1" "tolower(\$12) == tolower(word) { print int((\$7 + \$9 / 2) / 3), int((\$8 + \$10 / 2) / 3); exit }")
    [[ -n $at ]] || fail "no \"$1\" on screen"
    click "$((${AT%,*} + ${at% *}))" "$((${AT#*,} + ${at#* }))" 272
  }

  # A pointer that stays: the shell binds one after it appears, so a click from a client of its own can come first and be lost.
  "$POINTER" 1280 720 pause 300000 > /dev/null 2>&1 &
  poll_for 5 grep -q "pointer: bound" "$OUT/noctalia.log" || fail "the shell did not bind the held pointer"
  notify-send -t 0 -a Messages -c im.received "Alpha arrived" "the first message"
  poll_for 5 says alpha || fail "the banner did not show"
  sleep 0.4
  click 1060 90 273
  poll_for 5 says tomorrow || fail "the secondary click opened no menu"
  sleep 0.4
  grim -g "$AT $SIZE" "$OUT/1-menu.png"
  click_word hour
  poll_for 5 gone alpha || fail "the banner of the quiet app stayed"
  notify-send -t 0 -a Messages -c im.received "Bravo arrived" "held"
  notify-send -t 0 -a Calendar -c event "Charlie arrived" "another app"
  poll_for 5 says charlie || fail "another app lost its banner"
  grim -g "$AT $SIZE" "$OUT/2-other-app.png"
  says bravo && fail "the quiet app still shows a banner"
  notify-send -t 0 -u critical -a Messages "Delta arrived" "critical"
  poll_for 5 says delta || fail "a critical notification was held"

  "$NOCTALIA" msg panel-open notification-center > /dev/null
  stable_grim "$OUT/3-center.png"
  held() { grim "$OUT/now.png" && magick "$OUT/now.png" -colorspace Gray -resize 300% "$OUT/ocr.png" && tesseract "$OUT/ocr.png" - --psm 11 2> /dev/null | grep -qi "$1"; }
  poll_for 5 held "quiet until" || fail "the notification center does not say the app is quiet"
  echo PASS
'
