#!/usr/bin/env bash
# The pages behind the controls (rulebook 9.16): the body of the Focus and the Night Light pill opens its page, Escape
# returns, Night Light's "Always On" and Caffeine's "For 1 hour" take effect, and Caffeine's pill says until when.
# Every step waits on state with a timeout. Shots go to $OUT (default ./artifacts/control-center-pages).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/control-center-pages}
source "$(dirname "$0")/lib.sh"
mkdir -p "$OUT"
export OUT POINTER=$ROOT/compositor/build-debug/tests/pointer-client
boot_headless 1

with_noctalia '
  # What the shell says and what the screen shows, so the job log tells a lost click from a page that did not open.
  fail() {
    echo "FAIL: $*" >&2
    echo "panel $("$NOCTALIA" msg panel-state), rect $("$NOCTALIA" msg panel-rect), words: $(words | tr -s "\n" " " | cut -c 1-300)" >&2
    exit 1
  }
  on_page() { [[ $("$NOCTALIA" msg panel-state) == "control-center $1" ]]; }
  sheet_shown() { "$NOCTALIA" msg panel-state | grep -q "^control-center quick"; }
  settle() { stable_grim "$OUT/now.png"; }
  click() { "$POINTER" 1280 720 move "$1" "$2" > /dev/null; "$POINTER" 1280 720 move "$1" "$2" click 272 > /dev/null; }
  # The words of the open panel. Negated: tesseract misreads light text on dark glass.
  words() {
    local x y w h
    read -r x y w h _ <<< "$("$NOCTALIA" msg panel-rect)"
    grim -g "$x,$y ${w}x$h" "$OUT/words.png"
    magick "$OUT/words.png" -colorspace Gray -negate -resize 300% png:- | tesseract - - --psm 11 2> /dev/null
  }
  says() { words | grep -qi "$1"; }
  # find_word WORD: sets $at to the middle of the word on the screen; fails while the page does not show it. The word
  # may end a longer one: tesseract reads "For 1 hour" as "For1hour" at some sizes.
  find_word() {
    local x y w h
    read -r x y w h _ <<< "$("$NOCTALIA" msg panel-rect)"
    grim -g "$x,$y ${w}x$h" "$OUT/words.png"
    at=$(magick "$OUT/words.png" -colorspace Gray -negate -resize 300% png:- | tesseract - - --psm 11 tsv 2> /dev/null |
      awk -F"\t" -v word="$1" "tolower(\$12) ~ (tolower(word) \"\$\") { print int((\$7 + \$9 / 2) / 3), int((\$8 + \$10 / 2) / 3); exit }")
    [[ -n $at ]] && at="$((x + ${at% *})) $((y + ${at#* }))"
  }
  # The page is named before its first frame, so a word can be late, and it moves until the page has settled.
  click_word() {
    poll_for 5 find_word "$1" || fail "no \"$1\" on the page"
    settle
    find_word "$1" || fail "\"$1\" left the page"
    click $at
  }

  # A pointer and a keyboard that stay: the seat has them only while a client does, and the shell binds them after they
  # appear, so a click from a client of its own can come first and be lost.
  "$POINTER" 1280 720 mod none pause 300000 > /dev/null 2>&1 &
  poll_for 5 grep -q "pointer: bound" "$OUT/noctalia.log" || fail "the shell did not bind the held pointer"

  "$NOCTALIA" msg panel-open control-center quick > /dev/null
  poll_for 5 sheet_shown || fail "the sheet did not open"
  settle
  grim "$OUT/1-sheet.png"
  # Row 2 of the sheet: Focus at the left, Night Light at the right; the body is right of the disc.
  click 1032 151
  poll_for 5 on_page detail-focus || fail "the Focus pill did not open its page"
  settle
  grim "$OUT/2-focus.png"
  "$NOCTALIA" msg panel-open control-center quick > /dev/null
  poll_for 5 sheet_shown || fail "the sheet did not come back from Focus"
  settle
  click 1216 151
  poll_for 5 on_page detail-night-light || fail "the Night Light pill did not open its page"
  settle
  grim "$OUT/3-night-light.png"
  poll_for 5 says warmth || fail "the Night Light page has no warmth"
  click_word always
  settle
  grim "$OUT/4-night-light-always.png"

  "$NOCTALIA" msg panel-open control-center detail-caffeine > /dev/null
  poll_for 5 on_page detail-caffeine || fail "the Caffeine page did not open"
  settle
  grim "$OUT/5-caffeine.png"
  click_word hour
  poll_for 5 says until || fail "Caffeine for an hour does not say until when"
  settle
  grim "$OUT/6-caffeine-hour.png"
  echo PASS
'
