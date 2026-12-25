#!/usr/bin/env bash
# The timers in the bar (docs/design/rulebook/08-layout.md, "Timers"), in the Andromeda bar and on a Windows taskbar.
# Fails when:
#   - a timer does not show after the clock, or an event at hand or another running thing takes its pill,
#   - two timers take two pills, or the pill does not say the next to end,
#   - its button does not pause, go on or answer, or a press does not open the timer card,
#   - a key of the card does something else, or the card stays after the last timer.
# Shots go to $OUT (default ./artifacts/timer-pill).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/timer-pill}
source "$(dirname "$0")/lib.sh"
export POINTER=$ROOT/compositor/build-debug/tests/pointer-client

boot_headless 1
CAL=$RUNTIME/calendars/day
mkdir -p "$CAL"
at() { date -u -d "$1" +%Y%m%dT%H%M%SZ; }
printf 'BEGIN:VCALENDAR\r\nVERSION:2.0\r\nPRODID:-//timer//EN\r\nBEGIN:VEVENT\r\nUID:review@local\r\nDTSTAMP:%s\r\nDTSTART:%s\r\nDTEND:%s\r\nSUMMARY:Review\r\nEND:VEVENT\r\nEND:VCALENDAR\r\n' \
  "$(at now)" "$(at "40 minutes")" "$(at "70 minutes")" > "$CAL/review.ics"
export CONFIG=$RUNTIME/home/.config/andromeda/shell/config.toml
printf '\n[weather]\nenabled = false\n\n[calendar]\nenabled = true\n\n[calendar.account.local]\ntype = "vdir"\npath = "%s"\n' \
  "$RUNTIME/calendars" >> "$CONFIG"

HELPERS='
  fail() { echo "FAIL: $*" >&2; "$NOCTALIA" msg live-places >&2; "$NOCTALIA" msg timer-status >&2; exit 1; }
  msg() { "$NOCTALIA" msg "$@"; }
  bar() { msg live-places | paste -sd "," -; }
  bar_says() { bar | grep -qE "$1"; }
  expect() { poll_for 12 bar_says "$1" || fail "$2: wanted $1, got $(bar)"; }
  id() { msg timer-status | jq -r ".[] | select(.name == \"$1\") | .id"; }
  panel_is() { [[ $(msg panel-state) == "$1" ]]; }
  no_timers() { [[ $(msg timer-status | jq length) == 0 ]]; }
  press() { "$POINTER" 1280 720 move "$1" "$2" pause 200 click 272 > /dev/null; }
  away() { "$POINTER" 1280 720 move 640 400 > /dev/null; }
  # evdev: Space 57, Delete 111.
  key() { "$POINTER" 1280 720 keyboard-only tap "$1" > /dev/null; settle_shell; }
  # The seat has a keyboard only while a virtual one exists.
  tail -f /dev/null | "$POINTER" 1280 720 keyboard-only mod none hold > /dev/null &
'

# The Andromeda bar: the pill after the clock is 728 to 888, its button 16 from the end.
with_noctalia "$HELPERS"'
  expect "Review\|" "an event at hand"
  msg timer-start 10 Tea > /dev/null
  expect ",Tea\|(10:00|9:5[0-9])\|player-pause$" "a timer, over the event at hand"
  settle_shell; grim -g "320,0 640x48" "$OUT/running.png"

  # Another running thing waits behind it, and one that ends sooner takes the words.
  notify-send -p -t 0 -a Backup -h boolean:x-andromeda-resident:true -A resume=Resume Photos "81 left" > "$OUT/job.txt" &
  sleep 1
  expect ",Tea\|[0-9:]+\|player-pause$" "a paused job beside the timer"
  gdbus call --session --dest org.freedesktop.Notifications --object-path /org/freedesktop/Notifications \
    --method org.freedesktop.Notifications.CloseNotification "$(head -n 1 "$OUT/job.txt")" > /dev/null
  msg timer-start 5 Eggs > /dev/null
  expect ",Eggs\|(5:00|4:5[0-9])\|player-pause$" "two timers"
  away; sleep 2; settle_shell; grim -g "320,0 640x48" "$OUT/two.png"

  # Its button pauses the one it names, which stays a moment; then the other is the next to end.
  press 872 24
  expect ",Eggs\|[0-9:]+\|player-play$" "a pause of the first, still there"
  expect ",Tea\|[0-9:]+\|player-pause$" "a pause of the first"
  msg timer-stop "$(id Eggs)" > /dev/null
  press 872 24
  expect ",Tea\|[0-9:]+\|player-play$" "a pause"
  away; settle_shell; grim -g "320,0 640x48" "$OUT/paused.png"
  press 872 24
  expect ",Tea\|[0-9:]+\|player-pause$" "it goes on"

  # The rest of the pill opens the card, and the keys work there.
  press 790 24
  poll_for 5 panel_is timer || fail "the pill does not open the timer card: $(msg panel-state)"
  away; settle_shell; sleep 1; grim "$OUT/card.png"
  key 57
  expect ",Tea\|[0-9:]+\|player-play$" "Space in the card"
  key 57
  expect ",Tea\|[0-9:]+\|player-pause$" "Space again"
  key 111
  poll_for 5 no_timers || fail "Delete did not stop it"
  card_gone() { ! panel_is timer; }
  poll_for 5 card_gone || fail "the card stays without a timer"
  expect "Review\|" "the event is back"

  # Ended: it waits for an answer, and the button gives it.
  msg timer-start 1s Oven > /dev/null
  expect ",Oven\|Done\|check$" "an ended timer"
  msg timer-stop "$(id Oven)" > /dev/null
  poll_for 5 no_timers || fail "it was not stopped"
'

cat >> "$CONFIG" <<'CONFIG_END'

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
CONFIG_END

# The taskbar: places of 160 from 12 on, 8 apart; two at 1280 px.
with_noctalia "$HELPERS"'
  bar_reserved() {
    area=$("$ANDROMEDA" outputs --json | jq -r ".[0].usable_area.height // empty" 2> /dev/null || true)
    [[ -n $area && $area -lt 720 ]]
  }
  WAIT_S=10 wait_for "the bottom bar reserved no row" bar_reserved
  y=$(( (720 + area) / 2 ))
  msg timer-start 10 Tea > /dev/null
  expect ",Tea\|(10:00|9:5[0-9]) left\|player-pause$" "a timer on the taskbar"
  press 325 "$y"
  expect ",Tea\|[0-9:]+ left\|player-play$" "a pause on the taskbar"
  press 240 "$y"
  poll_for 5 panel_is timer || fail "the place does not open the timer card: $(msg panel-state)"
  away; settle_shell; sleep 1; grim "$OUT/taskbar.png"
'
echo "PASS; artifacts: $OUT"

for p in running two paused card taskbar; do echo "SHOT $p $(base64 -w0 "$OUT/$p.png")"; done
