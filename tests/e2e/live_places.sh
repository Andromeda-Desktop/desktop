#!/usr/bin/env bash
# The Windows layout's live places (docs/design/rulebook/08-layout.md): a running thing takes a free place left of Start
# and keeps it until it ends, one more waits as "+1", nothing slides, and the place under the pointer keeps what it
# shows. Resident notices (a paused job) stand in for the running things: they need no phone, recorder or file daemon.
# Fails when a thing changes places, the waiting one takes the wrong place, Start moves, or a button does not reach it.
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/live-places}
source "$(dirname "$0")/lib.sh"
POINTER=$ROOT/compositor/build-debug/tests/pointer-client

boot_headless 1
export ROOT
cat >> "$RUNTIME/home/.config/andromeda/shell/config.toml" <<'CONFIG'

[bar.default]
position = "bottom"
islands = false
start = ["live_places"]
center = ["start", "search_pill", "task_view", "windows_taskbar"]
thickness = 48
margin_ends = 0
margin_edge = 0
padding = 12
padding_end = 0
widget_spacing = 4
end = ["tray", "group:status", "windows_clock", "notifications", "show_desktop"]
[[bar.default.capsule_group]]
id = "status"
members = ["status_network", "status_volume", "status_battery"]
fill = "#00000000"
radius = 12
hover_as_one = false

[dock]
enabled = false
[weather]
enabled = false
[accessibility]
ui_scale = 1.0
CONFIG

with_noctalia '
  fail() { echo "FAIL: $*"; "$NOCTALIA" msg live-places; exit 1; }
  bar_reserved() {
    area=$("$ANDROMEDA" outputs --json | jq -r ".[0].usable_area.height // empty" 2> /dev/null || true)
    [[ -n $area && $area -lt 720 ]]
  }
  WAIT_S=10 wait_for "the bottom bar reserved no row" bar_reserved
  y=$(( (720 + area) / 2 ))
  row="0,$area 1280x$((720 - area))"
  start_cell="356,$((area + 4)) 40x40"
  places() { "$NOCTALIA" msg live-places | paste -sd "," -; }
  places_are() { [[ $(places) == "$1" ]]; }
  expect() { poll_for 5 places_are "$1" || fail "$2: wanted $1, got $(places)"; }
  # A paused job with a Resume button; prints its id, then the button that was pressed. It never expires (-t 0), like a
  # real one: with a time, notify-send leaves after it and the press has nobody to answer to.
  job() { notify-send -p -t 0 -a Backup -h boolean:x-andromeda-resident:true -A resume=Resume "$1" "$2" & }
  # Two places at 1280 px: no last file, no weather, no calendar, so the first offers a Focus and the second is empty.
  focus="Focus 25 min|Mutes pop-ups|"
  expect "$focus,-" "an idle bar"
  settle_shell
  stable_grim -g "$start_cell" "$OUT/start-idle.png"
  stable_grim -g "$row" "$OUT/idle.png"
  # Where a banner lies: beside the bar, at its end.
  above="700,$((area - 150)) 580x140"
  stable_grim -g "$above" "$OUT/above-idle.png"

  job Photos "81 left" > "$OUT/a.txt"
  expect "$focus,Photos|81 left|player-play" "the first job"
  job Music "12 left" > "$OUT/b.txt"
  expect "Music|12 left|player-play,Photos|81 left|player-play" "the second job"
  job Videos "3 left" > "$OUT/c.txt"
  expect "Music|12 left|player-play,Photos|81 left|player-play,+1" "the third job"
  # The banners go first; the bar keeps the three.
  "'"$POINTER"'" 1280 720 move 900 200 > /dev/null
  banners_gone() { stable_grim -g "$above" "$OUT/above.png"; cmp -s "$OUT/above-idle.png" "$OUT/above.png"; }
  poll_for 25 banners_gone || fail "the banners stayed"
  settle_shell
  # Not stable_grim: a screenshot is a capture too, and the places name nothing right after one.
  settle_shell; grim -g "$row" "$OUT/three.png"
  stable_grim -g "$start_cell" "$OUT/start-busy.png"
  cmp -s "$OUT/start-idle.png" "$OUT/start-busy.png" || fail "Start moved when the places filled"

  # The Photos button is pressed: 20 from the end of the second place. Its notice closes, the waiting one takes that
  # place once the pointer has left it, and Music stays where it is.
  "'"$POINTER"'" 1280 720 move 320 "$y" click 272 > /dev/null
  poll_for 5 grep -qx resume "$OUT/a.txt" || fail "the place did not press the button of its own job"
  "'"$POINTER"'" 1280 720 move 900 200 > /dev/null
  expect "Music|12 left|player-play,Videos|3 left|player-play" "after the first job ended"
  settle_shell
  settle_shell; grim -g "$row" "$OUT/two.png"

  # Someone else sees the screen (this client holds a capture session, as a screen share does): no job is named.
  "$ROOT/compositor/build-debug/tests/capture-client" > "$OUT/capture.log" 2>&1 &
  capture=$!
  expect "Paused job||player-play,Paused job||player-play" "while the screen is shared"
  kill "$capture"
  expect "Music|12 left|player-play,Videos|3 left|player-play" "after the share ended"

  # Light mode, for the picture.
  "$NOCTALIA" msg theme-mode-set light > /dev/null
  settle_shell
  settle_shell; grim -g "$row" "$OUT/two-light.png"
'
# The same things in the one capsule a menu bar of this width has.
sed -i 's/^position = .*/position = "top"/; s/^start = .*/start = ["brand", "macos_app"]/; s/^center = .*/center = []/; s/^end = .*/end = ["live_capsules", "macos_clock", "notifications"]/' \
  "$RUNTIME/home/.config/andromeda/shell/config.toml"
with_noctalia '
  fail() { echo "FAIL: $*"; "$NOCTALIA" msg live-places; exit 1; }
  places_are() { [[ $("$NOCTALIA" msg live-places | paste -sd "," -) == "$1" ]]; }
  poll_for 10 places_are "Focus|25 min|" || fail "the capsule of an idle menu bar"
  settle_shell
  stable_grim -g "0,0 1280x40" "$OUT/capsule-idle.png"
  notify-send -p -t 0 -a Backup -h boolean:x-andromeda-resident:true -A resume=Resume Photos "81 left" > "$OUT/d.txt" &
  poll_for 10 places_are "Photos||player-play" || fail "the capsule did not show the running job"
  settle_shell
  grim -g "0,0 1280x40" "$OUT/capsule-job.png"
'
echo "ok live_places"
