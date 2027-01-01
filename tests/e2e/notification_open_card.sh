#!/usr/bin/env bash
# A notification that arrives while a card is open in its corner does not lie on it: it waits, and shows when the card
# closes. In the Andromeda layout and with a full-width bar at the top and at the bottom. In the Andromeda layout the
# calendar opens under the clock, away from the corner, so a notification shows beside it at once.
# Every step waits on what the screen says where the notification opens: reading more of the wallpaper takes seconds.
# Shots go to $OUT (default ./artifacts/notification-open-card).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/notification-open-card}
source "$(dirname "$0")/lib.sh"
mkdir -p "$OUT"
export OUT

run_layout() (
  export LAYOUT=$1 AREA=$2 PANEL=$3
  boot_headless 1
  printf '%s\n' "$4" >> "$RUNTIME/home/.config/andromeda/shell/config.toml"
  with_noctalia '
    fail() {
      cp "$OUT/now.png" "$OUT/$LAYOUT-failed.png"
      echo "FAIL: $LAYOUT: $*; the screen says: $(tesseract "$OUT/ocr.png" - --psm 6 2> /dev/null | tr -s "\n" " ")" >&2
      exit 1
    }
    msg() { "$NOCTALIA" msg "$@"; }
    says() {
      grim -g "$AREA" "$OUT/now.png" &&
        magick "$OUT/now.png" -colorspace Gray -resize 300% "$OUT/ocr.png" &&
        tesseract "$OUT/ocr.png" - --psm 6 2> /dev/null | grep -qi "$1"
    }
    open_card() {
      msg panel-open "$1" > /dev/null
      wait_for "$LAYOUT: $1 did not open" eval "[[ \$(msg panel-state) == $1* ]]"
    }
    if [[ $LAYOUT == andromeda ]]; then
      open_card calendar
      settle_shell
      notify-send -t 4000 -a Messages -c im.received "Bravo arrived" "beside the calendar"
      poll_for 3 says bravo || fail "the notification waits for a card that is not in its corner"
      grim "$OUT/$LAYOUT-beside.png"
      msg panel-close > /dev/null
      left() { ! says bravo; }
      poll_for 10 left || fail "the notification beside the calendar did not leave"
    fi
    open_card "$PANEL"
    settle_shell
    notify-send -t 4000 -a Messages -c im.received "Alpha arrived" "while a card is open"
    sleep 1.5 # real time: a banner needs 0.4 s to show
    says alpha && fail "the notification lies on the open card"
    grim "$OUT/$LAYOUT-waits.png"
    msg panel-close > /dev/null
    poll_for 6 says alpha || fail "the notification did not show after the card closed"
    grim "$OUT/$LAYOUT-shows.png"
    gone() { ! says alpha; }
    poll_for 10 gone || fail "the notification did not leave"
    echo "PASS $LAYOUT"
  '
)

failed=0
run_layout andromeda "868,44 412x100" control-center '' || failed=1
run_layout top-bar "868,36 412x100" calendar '
[bar.default]
position = "top"
islands = false
start = []
center = []
end = [ "clock" ]
thickness = 32
margin_ends = 0
margin_edge = 0' || failed=1
run_layout taskbar "868,566 412x100" calendar '
[bar.default]
position = "bottom"
islands = false
start = []
center = []
end = [ "clock" ]
thickness = 48
margin_ends = 0
margin_edge = 0' || failed=1
((failed == 0)) && echo "PASS; artifacts: $OUT"
exit "$failed"
