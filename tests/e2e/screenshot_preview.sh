#!/usr/bin/env bash
# The previews in the corner after screenshots. Fails when:
#   - closing one of three takes the others off the screen, for however short a time,
#   - a second press of the close button, without moving the pointer, does not close the next one,
#   - two that nobody touches do not leave together within the time of one,
#   - one leaves under the pointer or while Tab moves on it,
#   - one stays after a press on it once the pointer has left.
# Every check runs; the failures are named as they come. Shots go to $OUT (default ./artifacts/screenshot-preview).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/screenshot-preview}
source "$(dirname "$0")/lib.sh"
export POINTER=$ROOT/compositor/build-debug/tests/pointer-client
boot_headless 1
rm -rf "$OUT/pictures" "$OUT/frames"
mkdir -p "$OUT/pictures" "$OUT/frames"
# The places below are for the size of 1.
printf '\n[accessibility]\nui_scale = 1.0\n' >> "$RUNTIME/home/.config/andromeda/shell/config.toml"

with_noctalia '
  failures=0
  note() { echo "FAIL: $*" >&2; failures=$((failures + 1)); }
  fail() { echo "FAIL: $*" >&2; exit 1; }
  pointer() { "$POINTER" 1280 720 "$@" > /dev/null; }
  away() { pointer move 640 300; }
  preview() {
    "$ANDROMEDA" layers --json | jq -r "[.[] | select(.namespace == \"andromeda-screenshot-preview\" and .mapped)][0] // empty | [.x, .y, .w, .h] | @tsv"
  }
  gone() { [[ -z $(preview) ]]; }
  height() { preview | cut -f 4; }
  tall() { [[ $(height) == "$1" ]]; }
  # gone_within SECONDS, by the clock: a slow computer looks less often, not longer.
  gone_within() {
    local end=$(($(date +%s%N) + $1 * 1000000000))
    until gone; do (($(date +%s%N) < end)) || return 1; sleep 0.1; done
  }
  # The card is 248 high; each of the two edges behind it adds 16.
  shoot() {
    [[ $("$NOCTALIA" msg screenshot-fullscreen --save-to-file --directory "$OUT/pictures") == ok ]] || fail "no picture taken"
    wait_for "no preview for picture $1" tall "$2"
  }
  # Closes what is left, for the next check.
  clear_all() {
    for _ in {1..5}; do
      ! gone || break
      pointer move "$close_x" "$button_y" pause 200 click 272 pause 600
    done
    away
    gone || fail "the close button does not close the preview"
  }
  # How far a picture is from the empty corner, 0 to 65535.
  distance() { { magick compare -metric MAE "$1" "$OUT/empty.png" null: 2>&1 || true; } | cut -d " " -f 1 | cut -d . -f 1; }

  # A pointer that stays: the shell binds one after it appears.
  "$POINTER" 1280 720 move 640 300 pause 300000 > /dev/null 2>&1 &
  wait_for "the held pointer" grep -q "pointer: bound" "$OUT/noctalia.log"
  # The seat has a keyboard only while a virtual one exists.
  tail -f /dev/null | "$POINTER" 1280 720 keyboard-only mod none hold > /dev/null &
  settle_shell
  grim "$OUT/before.png"

  # Three, two of them closed on one spot.
  shoot 1 248; shoot 2 264; shoot 3 280
  read -r x y w h < <(preview)
  magick "$OUT/before.png" -crop "${w}x248+$x+$((y + h - 248))" +repage "$OUT/empty.png"
  region="$x,$((y + h - 248)) ${w}x248"
  close_x=$((x + w - 32)) copy_x=$((x + 32)) button_y=$((y + h - 32))
  pointer move "$close_x" "$button_y"
  sleep 0.6 # real time: the last one has come up
  grim "$OUT/three.png"
  grim -g "$region" "$OUT/card.png"
  shown=$(distance "$OUT/card.png")
  ((shown > 150)) || fail "the preview does not show: $shown"
  (n=1000; while [[ ! -e $OUT/frames/stop ]]; do grim -t ppm -g "$region" "$OUT/frames/$((n++)).ppm"; done) &
  frames=$!
  pointer pause 200 click 272 pause 900 click 272 pause 900
  touch "$OUT/frames/stop"
  wait "$frames"
  grim "$OUT/one.png"
  tall 248 || note "two presses on the close button of three left a height of $(height), not one card of 248"
  taken=0 lost=0
  for frame in "$OUT"/frames/*.ppm; do
    taken=$((taken + 1))
    (($(distance "$frame") * 2 > shown)) || { lost=$((lost + 1)); magick "$frame" "$OUT/lost-$lost.png"; }
  done
  echo "frames: $taken, without a card: $lost (a card is $shown away from the empty corner)"
  ((taken >= 10)) || fail "only $taken frames"
  ((lost == 0)) || note "closing one took the others away in $lost of $taken frames"
  clear_all

  # Two that nobody touches: the time of one is 6 seconds.
  shoot 4 248; shoot 5 264
  gone_within 9 || note "two previews are still there 9 seconds after the last picture"
  clear_all

  # Under the pointer it stays; a press on a button does not keep it once the pointer has left.
  shoot 6 248
  pointer move "$copy_x" "$button_y" pause 200 click 272
  sleep 7.5 # real time: longer than it rests
  tall 248 || note "the preview left under the pointer"
  away
  gone_within 9 || note "a preview that was pressed stays after the pointer has left"
  clear_all

  # Someone who moves on it with the keyboard has it for as long as it has the keys. evdev: Tab 15.
  shoot 7 248
  pointer move "$copy_x" "$button_y" pause 200 click 272
  "$POINTER" 1280 720 keyboard-only tap 15 > /dev/null
  away
  sleep 7.5 # real time: longer than it rests
  tall 248 || note "the preview left while Tab moved on it"

  ((failures == 0)) || exit 1
'
rm -rf "$OUT/frames"
echo "PASS; artifacts: $OUT"
