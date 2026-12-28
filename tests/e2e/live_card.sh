#!/usr/bin/env bash
# The card of everything live (docs/design/rulebook/09a, "live card"): a place that says "+1" opens it, and so does its
# key command; the arrows, Tab, Enter and Escape work in it. Resident notices stand in for the running things. Fails when:
#   - the press on "+1" opens something else, or a running thing is missing in the card,
#   - Down, Tab and Enter do not press the button of the second row, or press another one,
#   - the ended thing keeps its row, Escape does not close the card, or the command does not open it with nothing running.
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/live-card}
source "$(dirname "$0")/lib.sh"
export POINTER=$ROOT/compositor/build-debug/tests/pointer-client

boot_headless 1
printf '\n[accessibility]\nui_scale = 1.0\n' >> "$RUNTIME/home/.config/andromeda/shell/config.toml"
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
CONFIG

with_noctalia '
  fail() { echo "FAIL: $*"; "$NOCTALIA" msg live-places; echo "card:"; "$NOCTALIA" msg live-card; exit 1; }
  bar_reserved() {
    area=$("$ANDROMEDA" outputs --json | jq -r ".[0].usable_area.height // empty" 2> /dev/null || true)
    [[ -n $area && $area -lt 720 ]]
  }
  WAIT_S=10 wait_for "the bottom bar reserved no row" bar_reserved
  y=$(( (720 + area) / 2 ))
  # The seat has a keyboard only while a virtual one exists.
  tail -f /dev/null | "$POINTER" 1280 720 keyboard-only mod none hold > /dev/null &
  places() { "$NOCTALIA" msg live-places | paste -sd "," -; }
  card() { "$NOCTALIA" msg live-card; }
  card_has() { card | grep -qxF "$1"; }
  card_closed() { [[ $(card) == none ]]; }
  key() { "$POINTER" 1280 720 keyboard-only tap "$1" > /dev/null; settle_shell; }
  job() { notify-send -p -t 0 -a Backup -h boolean:x-andromeda-resident:true -A resume=Resume "$1" "$2" & }

  "$NOCTALIA" msg panel-toggle live > /dev/null
  card_open() { ! card_closed; }
  poll_for 5 card_open || fail "the command does not open the card"
  [[ $(card | grep -c "|player-play$") == 0 ]] || fail "a quiet card has a running row"
  settle_shell
  stable_grim "$OUT/quiet.png"
  key 1
  poll_for 5 card_closed || fail "Escape did not close the quiet card"

  # Where a banner lies: beside the bar, at its end.
  above="700,$((area - 150)) 580x140"
  stable_grim -g "$above" "$OUT/above-idle.png"
  job Photos "81 left" > "$OUT/a.txt"
  first() { [[ $(places) == *"Photos|81 left|player-play"* ]]; }
  poll_for 5 first || fail "the first job has no place"
  job Music "12 left" > "$OUT/b.txt"
  second() { [[ $(places) == *"Music|12 left|player-play"* ]]; }
  poll_for 5 second || fail "the second job has no place"
  job Videos "3 left" > "$OUT/c.txt"
  waits() { [[ $(places) == *",+1" ]]; }
  poll_for 5 waits || fail "the third job does not wait"
  banners_gone() { stable_grim -g "$above" "$OUT/above.png"; cmp -s "$OUT/above-idle.png" "$OUT/above.png"; }
  poll_for 25 banners_gone || fail "the banners stayed"

  # "+1" stands in the last place.
  row=2
  "$POINTER" 1280 720 move $((12 + (row - 1) * 168 + 60)) "$y" click 272 > /dev/null
  "$POINTER" 1280 720 move 900 200 > /dev/null
  poll_for 5 card_open || fail "the press on the place with +1 opens no card"
  for want in "Photos|81 left||player-play" "Music|12 left||player-play" "Videos|3 left||player-play"; do
    card_has "$want" || fail "the card misses $want"
  done
  settle_shell
  stable_grim "$OUT/busy.png"

  # The second row, its button, Enter. The rows are newest first.
  title=$(card | sed -n 2p | cut -d "|" -f 1)
  key 108
  stable_grim "$OUT/row.png"
  key 15
  stable_grim "$OUT/button.png"
  key 28
  gone() { ! card | grep -q "^$title|"; }
  poll_for 5 gone || fail "Enter on the button of $title did not end it"
  case $title in Photos) file=a ;; Music) file=b ;; *) file=c ;; esac
  grep -qx resume "$OUT/$file.txt" || fail "the button of $title did not reach its job"
  [[ $(cat "$OUT"/[abc].txt | grep -cx resume) == 1 ]] || fail "another job heard the press"
  key 1
  poll_for 5 card_closed || fail "Escape did not close the card"
'
echo "ok live_card"
