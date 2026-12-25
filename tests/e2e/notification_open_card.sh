#!/usr/bin/env bash
# A notification that arrives while the calendar is open does not lie on it: it waits, and shows when the calendar
# closes. In the Andromeda layout and with a full-width bar at the top and at the bottom.
# Every step waits on what the screen says. Shots go to $OUT (default ./artifacts/notification-open-card).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/notification-open-card}
source "$(dirname "$0")/lib.sh"
mkdir -p "$OUT"
export OUT

run_layout() (
  export LAYOUT=$1 AREA=$2
  boot_headless 1
  printf '%s\n' "$3" >> "$RUNTIME/home/.config/andromeda/shell/config.toml"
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
    msg panel-open calendar > /dev/null
    wait_for "$LAYOUT: the calendar did not open" eval "[[ \$(msg panel-state) == calendar* ]]"
    settle_shell
    notify-send -t 4000 -a Messages "Alpha arrived" "while the calendar is open"
    sleep 1.5 # real time: a banner needs 0.4 s to show
    says alpha && fail "the notification lies on the open calendar"
    grim "$OUT/$LAYOUT-waits.png"
    msg panel-close > /dev/null
    poll_for 6 says alpha || fail "the notification did not show after the calendar closed"
    grim "$OUT/$LAYOUT-shows.png"
    gone() { ! says alpha; }
    poll_for 10 gone || fail "the notification did not leave"
    echo "PASS $LAYOUT"
  '
)

failed=0
run_layout andromeda "440,0 400x620" '' || failed=1
run_layout top-bar "840,0 440x640" '
[bar.default]
position = "top"
islands = false
start = []
center = []
end = [ "clock" ]
thickness = 32
margin_ends = 0
margin_edge = 0' || failed=1
run_layout taskbar "840,80 440x640" '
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
