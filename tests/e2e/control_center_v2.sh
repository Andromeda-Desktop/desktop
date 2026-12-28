#!/usr/bin/env bash
# Control center v2 flow (rulebook 9.16): the Dark Mode tile toggles the theme, the Wi-Fi chevron opens the detail page and
# back returns, a tile drag does not toggle, edit mode removes a tile and Done persists [control_center] quick_tiles.
# Every step waits on state (theme value, a changed panel crop, the saved file) with a timeout. Shots go to $OUT
# (default ./artifacts/control-center-v2).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/control-center-v2}
source "$(dirname "$0")/lib.sh"
mkdir -p "$OUT"
export OUT POINTER=$ROOT/compositor/build-debug/tests/pointer-client
boot_headless 1
printf '\n[accessibility]\nui_scale = 1.0\n' >> "$RUNTIME/home/.config/andromeda/shell/config.toml"

with_noctalia '
  fail() { echo "FAIL: $*" >&2; exit 1; }
  theme_is() { [[ $("$NOCTALIA" msg theme-mode-get 2> /dev/null) == *"$1"* ]]; }
  # The sheet crop (below the bar clock) differs from the last shot kept in $OUT/last.png.
  panel_changed() {
    grim "$OUT/now.png" && python3 -I - "${1:-$OUT/last.png}" "$OUT/now.png" "${BOX:-880,60,1280,500}" <<PY
import sys
from PIL import Image, ImageChops
box = tuple(int(v) for v in sys.argv[3].split(","))
a, b = (Image.open(p).convert("RGB").crop(box) for p in sys.argv[1:3])
# The glass tint eases on its backdrop sample and can drift 1-2 levels; a real page change differs by ~200.
sys.exit(0 if ImageChops.difference(a, b).point(lambda v: 255 if v > 4 else 0).getbbox() else 1)
PY
  }
  # The pills and footer only: a keyboard focus ring on a tile must not decide a match.
  panel_matches() { ! BOX=880,245,1280,395 panel_changed "$1"; }
  # settle: wait until two shots 0.2 s apart are equal (animations done).
  settle() { stable_grim "$OUT/now.png"; }
  # The page, its size and what differs from REF, so the job log tells a lost key from a sheet that came back changed.
  why() {
    echo "panel $("$NOCTALIA" msg panel-state), rect $("$NOCTALIA" msg panel-rect), was rect ${rect:-}" >&2
    python3 -I - "$1" "$OUT"/press-miss-*.png <<PY >&2
import sys
from PIL import Image, ImageChops
ref, *shots = (Image.open(p).convert("RGB").crop((880, 245, 1280, 395)) for p in sys.argv[1:])
for n, shot in enumerate(shots, 1):
    d = ImageChops.difference(ref, shot)
    print("miss", n, "differs in", d.point(lambda v: 255 if v > 4 else 0).getbbox(), "by up to", max(hi for _, hi in d.getextrema()))
PY
  }
  # step NAME X Y: click, wait for the sheet to change, keep the shot as $OUT/NAME.png.
  step() {
    "$POINTER" 1280 720 move "$2" "$3" > /dev/null
    "$POINTER" 1280 720 move "$2" "$3" click 272 move 5 715 > /dev/null
    poll_for 5 panel_changed || fail "$1: the sheet did not change"
    settle
    grim "$OUT/$1.png"; cp "$OUT/$1.png" "$OUT/last.png"
  }

  # A keyboard and a pointer that stay bound: the shell binds a new virtual one after it appears, and what that client
  # sends first is lost. The pointer-client calls below create one each; with these held, their input arrives at once.
  "$POINTER" 1280 720 mod none pause 300000 > /dev/null 2>&1 &
  holder=$!
  poll_for 5 grep -q "keyboard: bound" "$OUT/noctalia.log" || fail "the shell did not bind the held keyboard"
  "$NOCTALIA" msg theme-mode-set light > /dev/null
  poll_for 5 theme_is light || fail "theme did not become light"
  # The closed reference must show the wallpaper, which uploads after the keyboard binds.
  poll_for 5 grep -q "uploaded .*wallpaper" "$OUT/noctalia.log" || fail "the wallpaper did not load"
  stable_grim "$OUT/last.png"; cp "$OUT/last.png" "$OUT/closed.png"
  "$NOCTALIA" msg panel-open control-center quick > /dev/null
  poll_for 5 panel_changed || fail "the sheet did not open"
  # The page dots come in last. On a busy machine two shots can be equal before that, and a reference without them never
  # matches again.
  dots_shown() {
    grim "$OUT/now.png" && python3 -I - "$OUT/now.png" <<PY
import sys
from PIL import Image
dots = Image.open(sys.argv[1]).convert("L").crop((1083, 245, 1102, 252))
sys.exit(0 if dots.getextrema()[1] > 200 else 1)
PY
  }
  poll_for 10 dots_shown || fail "the page dots did not come in"
  settle
  grim "$OUT/1-page1.png"; cp "$OUT/1-page1.png" "$OUT/last.png"
  rect=$("$NOCTALIA" msg panel-rect)

  # The Wi-Fi chevron opens the Wi-Fi page; Escape returns to the sheet.
  step 3-wifi-page 1070 87
  cp "$OUT/1-page1.png" "$OUT/4-back.png"
  key() { local a=() k; for k in "$@"; do a+=(tap "$k"); done; "$POINTER" 1280 720 "${a[@]}" > /dev/null; }
  # press_until REF KEY: a key can still be lost while the shell takes focus of a new virtual keyboard, so resend
  # until the screen matches REF (at most 3 sends).
  press_until() { local ref=$1 try; shift; for try in 1 2 3; do key "$@"; poll_for 2 panel_matches "$ref" && return 0; cp "$OUT/now.png" "$OUT/press-miss-$try.png"; done; why "$ref"; return 1; }
  press_until "$OUT/4-back.png" 1 || fail "Escape did not return from the Wi-Fi page"
  cp "$OUT/4-back.png" "$OUT/last.png"
  for try in 1 2 3; do key 53; poll_for 2 panel_changed && break; done
  panel_changed || fail "/ did not open the search"
  cp "$OUT/now.png" "$OUT/last.png"
  key 17 23
  poll_for 5 panel_changed || fail "typing did not filter the search"
  cp "$OUT/now.png" "$OUT/last.png"
  key 28
  poll_for 5 panel_changed || fail "the search did not open the Wi-Fi page"
  settle
  grim "$OUT/3-wifi-detail.png"
  step 6d-back 940 80

  # A keyboard that already sent events needs no priming: "/" right after Escape reopens the search. The page left by
  # Escape must not keep keyboard focus in its text field.
  "$POINTER" 1280 720 tap 53 tap 1 tap 53 > /dev/null
  cp "$OUT/4-back.png" "$OUT/last.png"
  poll_for 5 panel_changed || fail "an unprimed / after Escape did not reopen the search"
  panel_matches "$OUT/closed.png" && fail "the sheet closed instead of reopening the search"
  # Escape: search -> sheet, from a search at rest: its shadow and clip must not stay behind the tiles.
  # The caret blinks, so two pictures of the search may never be equal.
  "$ANDROMEDA" settle > /dev/null
  press_until "$OUT/4-back.png" 1 || fail "Escape did not return from the search to the sheet"
  # Escape: Wi-Fi page -> sheet -> closed.
  step 6e-wifi-again 1070 87
  press_until "$OUT/4-back.png" 1 || fail "Escape did not return from the Wi-Fi page"
  press_until "$OUT/closed.png" 1 || fail "a second Escape did not close the sheet"
  "$NOCTALIA" msg panel-open control-center quick > /dev/null
  cp "$OUT/closed.png" "$OUT/last.png"
  poll_for 5 panel_changed || fail "the sheet did not reopen"
  settle
  grim "$OUT/6f-reopened.png"; cp "$OUT/6f-reopened.png" "$OUT/last.png"

  "$POINTER" 1280 720 move 939 213 click 272 move 5 715 > /dev/null
  poll_for 5 theme_is dark || fail "Dark Mode tile did not switch the theme to dark"
  poll_for 5 panel_changed || fail "the sheet did not repaint dark"
  settle
  grim "$OUT/10-dark.png"; cp "$OUT/10-dark.png" "$OUT/last.png"

  # A drag that starts on the Dark Mode tile turns to page 2 and does not toggle the theme.
  "$POINTER" 1280 720 move 939 213 press 272 move 889 213 move 789 213 move 689 213 release 272 move 5 715 > /dev/null
  settle
  theme_is dark || fail "the tile drag toggled the theme"

  # The footer moves with the number of live sliders and device cards.
  read -r px py pw ph _ <<< "$("$NOCTALIA" msg panel-rect)"
  # Edit is the third of the four 40 px round buttons from the right end of the footer (gap 8, sheet padding 12).
  step 7-edit "$((px + pw - 12 - 116))" "$((py + ph - 32))"
  step 8-removed 932 108
  step 9-done 1235 64

  conf=$HOME/.local/state/andromeda/shell/overrides.toml
  poll_for 5 bash -c "[[ -n \"$conf\" ]] && grep -q quick_tiles \"$conf\"" || fail "quick_tiles was not saved"
  tiles=$(sed -n "/quick_tiles/,/]/p" "$conf")
  [[ $tiles == *bluetooth* ]] || fail "saved tiles lost Bluetooth: $tiles"
  [[ $tiles != *wifi* ]] || fail "saved tiles still hold Wi-Fi: $tiles"
  kill "$holder" 2> /dev/null || true
'
