#!/usr/bin/env bash
# A screenshot whose save fails while its preview already fades out by itself. A shim (save_fail_shim.c) makes the save
# fail in the middle of that fade. Fails when:
#   - the failed picture leaves with the others, or with nothing beside it,
#   - it leaves later without being closed, or its close button does not work.
# Both cases run; the failures are named as they come. Shots go to $OUT (default ./artifacts/screenshot-preview-save).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/screenshot-preview-frames}
source "$(dirname "$0")/lib.sh"
export POINTER=$ROOT/compositor/build-debug/tests/pointer-client HOLD_SAVE=$RUNTIME/hold-save
export SHIM=$RUNTIME/save-fail.so
cc -shared -fPIC -O2 -o "$SHIM" "$(dirname "$0")/save_fail_shim.c" $(pkg-config --cflags --libs wayland-client)
boot_headless 1
rm -rf "$OUT/pictures"
mkdir -p "$OUT/pictures"
# The places below are for the size of 1.
printf '\n[accessibility]\nui_scale = 1.0\n' >> "$RUNTIME/home/.config/andromeda/shell/config.toml"

# Only the shell gets the shim.
BEFORE_NOCTALIA='export LD_PRELOAD=$SHIM' with_noctalia '
  unset LD_PRELOAD
  failures=0
  note() { echo "FAIL: $*" >&2; failures=$((failures + 1)); }
  fail() { echo "FAIL: $*" >&2; exit 1; }
  preview() {
    "$ANDROMEDA" layers --json | jq -r "[.[] | select(.namespace == \"andromeda-screenshot-preview\" and .mapped)][0] // empty | [.x, .y, .w, .h] | @tsv"
  }
  gone() { [[ -z $(preview) ]]; }
  tall() { [[ $(preview | cut -f 4) == "$1" ]]; }
  said() { (($(grep -c "save-shim: $1" "$OUT/noctalia.log") >= $2)); }
  shoot() {
    [[ $("$NOCTALIA" msg screenshot-fullscreen --save-to-file --directory "$OUT/pictures") == ok ]] || fail "no picture taken"
    wait_for "no preview of height $1" tall "$1"
  }
  # Whether the corner differs from the empty one by half of what the first card did: it is there to see.
  corner() { grim -g "$region" "$OUT/$1.png"; }
  distance() { { magick compare -metric MAE "$OUT/$1.png" "$OUT/empty.png" null: 2>&1 || true; } | cut -d " " -f 1 | cut -d . -f 1; }
  seen() { corner "$1"; (($(distance "$1") * 2 > shown)); }

  # A pointer that stays: the shell binds one after it appears.
  "$POINTER" 1280 720 move 640 300 pause 300000 > /dev/null 2>&1 &
  wait_for "the held pointer" grep -q "pointer: bound" "$OUT/noctalia.log"
  settle_shell
  grim "$OUT/before.png"

  # late NAME NUMBER: the save that was held has failed in the fade; its card is the one that is left.
  late() {
    sleep 2 # real time: the fades of the capture itself are over, and the preview has seconds left
    touch "$HOLD_SAVE.fade"
    rm -rf "$OUT/frames"; mkdir -p "$OUT/frames"
    (n=1000; while [[ ! -e $OUT/frames/stop ]]; do grim -t ppm -g "$region" "$OUT/frames/$((n++)).ppm"; done) &
    local frames=$!
    WAIT_S=20 wait_for "no save failed in the fade" said failed "$2"
    rm "$HOLD_SAVE.fade"
    sleep 1 # real time: the fade is over
    touch "$OUT/frames/stop"; wait "$frames"
    local lowest=1000000 d f total=0
    for f in "$OUT"/frames/*.ppm; do d=$(magick compare -metric MAE "$f" "$OUT/empty.png" null: 2>&1 | cut -d " " -f 1 | cut -d . -f 1 || true); total=$((total+1)); ((d < lowest)) && lowest=$d; done
    echo "lowest $1: $((lowest * 100 / shown))% of a card in $total frames"
    if ! tall 248; then
      note "$1: the failed picture left with the fade"
      return 0
    fi
    seen "$1" || note "$1: the failed picture is there, but not to see"
    sleep 7.5 # real time: longer than a preview rests
    tall 248 || note "$1: the failed picture left later by itself"
    "$POINTER" 1280 720 move "$close_x" "$close_y" pause 200 click 272 pause 800 move 640 300 > /dev/null
    gone || note "$1: the close button does not close the failed picture"
  }

  touch "$HOLD_SAVE"
  shoot 248
  wait_for "the save was not held" said held 1
  read -r x y w h < <(preview)
  close_x=$((x + w - 32)) close_y=$((y + h - 32)) region="$x,$y ${w}x$h"
  magick "$OUT/before.png" -crop "${w}x$h+$x+$y" +repage "$OUT/empty.png"
  sleep 0.6 # real time: the card has come up
  corner card
  shown=$(distance card)
  ((shown > 150)) || fail "the preview does not show: $shown"
  late alone 1
  wait_for "a preview is left" gone

  touch "$HOLD_SAVE"
  shoot 248
  wait_for "the save was not held" said held 2
  shoot 264
  late behind 2

  ((failures == 0)) || exit 1
'
echo "PASS; artifacts: $OUT"
