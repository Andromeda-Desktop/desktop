#!/usr/bin/env bash
# An arriving notification shows in the trailing corner on the bar's side, in every desktop layout and beside a bar on
# any edge. Fails when:
#   - it opens anywhere else, or over the bar,
#   - it covers a wide dock, one that hides included, or the screenshot preview, or the preview opens over it,
#   - the clock steps aside for it, or a level that shows meanwhile takes it off the screen,
#   - it does not go away.
# Every check runs; the failures are named as they come. Shots go to $OUT (default ./artifacts/notification-corner).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/notification-corner}
source "$(dirname "$0")/lib.sh"
mkdir -p "$OUT/pictures"
export OUT
CONFIG=$RUNTIME/home/.config/andromeda/shell/config.toml

boot_headless 1
# The places below are for the size of 1. The time in the bar must not change between two shots.
printf '\n[accessibility]\nui_scale = 1.0\n\n[weather]\nenabled = false\n' >> "$CONFIG"
# Fourteen apps make a dock that reaches under the corner.
apps=$RUNTIME/home/.local/share/applications
mkdir -p "$apps"
pinned=
for i in {1..14}; do
  printf '[Desktop Entry]\nType=Application\nName=App %s\nExec=true\nIcon=application-x-executable\n' "$i" > "$apps/e2e.app$i.desktop"
  pinned+="\"e2e.app$i\", "
done
cp "$CONFIG" "$RUNTIME/base.toml"

cat > "$RUNTIME/checks.sh" <<'E2'
failures=0
note() { echo "FAIL: $NAME: $*" >&2; failures=$((failures + 1)); }
fail() { echo "FAIL: $NAME: $*" >&2; exit 1; }
msg() { "$NOCTALIA" msg "$@"; }
layer() { "$ANDROMEDA" layers --json | jq -r "[.[] | select(.namespace == \"$1\" and .mapped)][0] // empty | [.x, .y, .w, .h] | @tsv"; }
# box BEFORE AFTER: x y w h of what changed clearly, the text and the symbol of a card more than its glass.
box() {
  magick "$1" "$2" -compose difference -composite -colorspace Gray -threshold 12% -format '%w %h %@' info: |
    awk '{ split($3, g, /[x+]/); print g[3], g[4], g[1], g[2] }'
}
# same AREA A B: nothing changed there.
same() {
  local w h x y
  IFS='x+' read -r w h x y <<< "$1"
  magick "$2" "$3" -crop "${w}x$h+$x+$y" +repage "$OUT/part-%d.png"
  [[ $(magick "$OUT/part-0.png" "$OUT/part-1.png" -compose difference -composite -colorspace Gray -format '%[fx:maxima < 0.03]' info:) == 1 ]]
}
# The bar's row changes by itself (an unread mark, a new minute), so every comparison leaves it out: AREA is the rest.
notice() { # NAME TITLE: send one, wait for it, and set x y w h to its text's box
  settle_shell
  stable_grim "$OUT/$NAME-before.png"
  notify-send -t 0 -a Messages -c im.received "$1" "It opens in the corner"
  came() {
    grim "$OUT/now.png"
    magick "$OUT/$NAME-before.png" -crop "$AREA" +repage "$OUT/a.png"
    magick "$OUT/now.png" -crop "$AREA" +repage "$OUT/b.png"
    read -r x y w h < <(box "$OUT/a.png" "$OUT/b.png")
    ((w > 100 && w < 1000))
  }
  poll_for 6 came || fail "no notification showed"
  stable_grim "$OUT/$NAME.png"
  came
  IFS='x+' read -r _ _ ax ay <<< "$AREA"
  x=$((x + ax)) y=$((y + ay))
}
# The card is 360 wide and 76 high with one line of text. What stands out of it is its text at least, all of it at most.
in_card() { # LEFT TOP: of the card
  ((x >= $1 && x + w <= $1 + 360 && y >= $2 && y + h <= $2 + 76)) ||
    note "the notification is at $x,$y ${w}x$h, not in the card at $1,$2"
}
leaves() {
  msg notification-clear-active > /dev/null
  left() { grim "$OUT/now.png"; same "$AREA" "$OUT/$NAME-before.png" "$OUT/now.png"; }
  poll_for 6 left || note "the notification did not leave"
}
E2
export CHECKS=$RUNTIME/checks.sh

failed=0
run_case() { # NAME AREA CONFIG SCRIPT
  export NAME=$1 AREA=$2
  rm -f "$RUNTIME/home/.local/state/andromeda/shell/overrides.toml" # the layout an earlier case picked
  { cat "$RUNTIME/base.toml"; printf '%s\n' "$3"; } > "$CONFIG"
  if with_noctalia 'source "$CHECKS"; '"$4"'; ((failures == 0))'; then echo "PASS $NAME"; else failed=1; fi
}

# The four layouts, as Settings picks them.
layout='
  picked() { [[ $(msg desktop-layout-set "$NAME") == ok ]]; }
  poll_for 10 picked || fail "the layout was not set"
  sleep 1 # real time: the old bar and dock leave
'
beside='
  # The date and the end of its pill, and the notification without its time: a minute may pass between two shots.
  clock=100x32+560+8
  cp "$OUT/$NAME-before.png" "$OUT/clock.png"
  same "$clock" "$OUT/clock.png" "$OUT/$NAME.png" || note "the clock changed"
  msg volume-osd 60 > /dev/null
  sleep 0.6 # real time: the level shows for 1.5 s
  grim "$OUT/$NAME-level.png"
  same "240x50+922+60" "$OUT/$NAME.png" "$OUT/$NAME-level.png" || note "a level took the notification away"
'
run_case andromeda 1280x560+0+44 '' "$layout"'notice "Hello from Maya"; in_card 912 48; '"$beside"'
leaves'
run_case tiling 1280x560+0+44 '' "$layout"'notice "Hello from Maya"; in_card 912 48; '"$beside"'
leaves'
run_case macos 1280x560+0+36 '' "$layout"'notice "Hello from Maya"; in_card 912 40; leaves'
run_case windows 1280x660+0+0 '' "$layout"'notice "Hello from Maya"; in_card 912 588; leaves'

bottom='
[bar.default]
position = "bottom"
[dock]
enabled = true
place = "edge"
position = "bottom"
'
# A dock above a bottom bar, 64 high and 8 from it: a short one leaves the corner free, a wide one is passed, whether it
# shows or hides.
clear_of_dock='
  read -r dx dy dw dh < <(layer andromeda-dock)
  echo "$NAME: dock surface $dx,$dy ${dw}x$dh, notification $x,$y ${w}x$h"
'
run_case short-dock 1280x676+0+0 "$bottom"'hide = "never"
pinned = ["e2e.app1", "e2e.app2"]' 'notice "Hello from Maya"; in_card 912 596; leaves'
run_case wide-dock 1280x676+0+0 "$bottom"'hide = "never"
pinned = ['"$pinned"']' 'notice "Hello from Maya"; '"$clear_of_dock"'
  in_card 912 524; leaves'
run_case hiding-dock 1280x676+0+0 "$bottom"'hide = "always"
pinned = ['"$pinned"']' 'notice "Hello from Maya"; '"$clear_of_dock"'
  in_card 912 524; leaves'
# A bar at the side: the upper corner, and past a bar at the trailing edge.
run_case right-bar 1220x720+0+0 '
[bar.default]
position = "right"
[dock]
enabled = false' 'notice "Hello from Maya"; read -r bx _ < <(layer andromeda-bar-default); ((x + w <= 1280 - 40 && y >= 8 && y <= 30 && x > 800)) || note "the notification is at $x,$y ${w}x$h"; leaves'
run_case left-bar 1220x720+60+0 '
[bar.default]
position = "left"
[dock]
enabled = false' 'notice "Hello from Maya"; in_card 912 8; leaves'

# The screenshot preview stands in the lower corner: whichever comes second opens past the first.
shoot='
  shoot() {
    [[ $(msg screenshot-fullscreen --save-to-file --directory "$OUT/pictures") == ok ]] || fail "no picture taken"
    previewed() { read -r px py pw ph < <(layer andromeda-screenshot-preview) && [[ -n ${ph:-} ]]; }
    poll_for 6 previewed || fail "no preview"
  }
'
for side in taskbar pills; do
  config=$bottom'enabled = false'
  config=${config/enabled = true$'\n'/}
  [[ $side == pills ]] || config=$(printf '[bar.default]\nposition = "bottom"\nislands = false\nstart = []\ncenter = []\nend = ["clock"]\nthickness = 48\nmargin_ends = 0\nmargin_edge = 0\n[dock]\nenabled = false')
  run_case "preview-first-$side" 1280x660+0+0 "$config" "$shoot"'
    shoot
    sleep 0.6 # real time: the preview has come up
    grim "$OUT/$NAME-before.png"
    notify-send -t 0 -a Messages -c im.received "Hello from Maya" "It opens in the corner"
    sleep 1 # real time: it has opened
    grim "$OUT/$NAME.png"
    same "${pw}x248+$px+$((py + ph - 248))" "$OUT/$NAME-before.png" "$OUT/$NAME.png" || note "the notification covers the preview"
    for shot in "$NAME-before" "$NAME"; do magick "$OUT/$shot.png" -crop "$AREA" +repage "$OUT/part-$shot.png"; done
    read -r x y w h < <(box "$OUT/part-$NAME-before.png" "$OUT/part-$NAME.png")
    ((h > 0 && y + h < py)) || note "the notification at $x,$y ${w}x$h is not above the preview at $px,$py"'
  run_case "preview-second-$side" 1280x660+0+0 "$config" "$shoot"'
    notice "Hello from Maya"
    ((x >= 912 && y > 560)) || note "the notification is at $x,$y ${w}x$h"
    shoot
    sleep 1 # real time: the preview has come up
    grim "$OUT/$NAME-both.png"
    ((py + ph < y)) || note "the preview at $px,$py ${pw}x$ph covers the notification at $x,$y"
    # Its symbol and words; its time is at the other end, and a minute may have passed.
    same "240x50+922+606" "$OUT/$NAME.png" "$OUT/$NAME-both.png" || note "the notification changed under the preview"'
done
((failed == 0)) && echo "PASS; artifacts: $OUT"
exit "$failed"
