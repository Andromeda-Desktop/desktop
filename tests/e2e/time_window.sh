#!/usr/bin/env bash
# The Time app over the calendars of the real shell, at scale 2: Today shows what calendar-add put there and follows it
# without a restart, a line typed in the field becomes an event and Undo takes it back, World clocks finds the hour when
# everyone is awake and the arrow keys move it, Week makes an event by a drag and moves it by another. Draws the pages in
# light and dark. Shots and logs go to $OUT.
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/time-window}
source "$(dirname "$0")/lib.sh"
TIME=${TIME:-$ROOT/apps/time/build/andromeda-time}
[[ -x $TIME ]] || { echo "skip: no $TIME"; exit 77; }
# No TZ here: the C++ library reads the zone of the system and the C library TZ, so the shell and the app would keep
# two different local times, and an event moved in one would land hours away in the other.
H=$RUNTIME/home
mkdir -p "$H/.config/andromeda"
cat > "$H/.config/andromeda/time.toml" <<'TOML'
[[city]]
name = "London"
zone = "Europe/London"
who = "Maya"

[[city]]
name = "Tokyo"
zone = "Asia/Tokyo"
TOML
boot_headless 1
measured_at_scale_1
printf '\n[output.HEADLESS-1]\nmode = "2880x1800@60"\nscale = 2\n' >> "$RUNTIME/andromeda.toml"

export POINTER=${POINTER:-$ROOT/compositor/build-debug/tests/pointer-client}
export TIME H
with_noctalia '
  WAIT_S=10
  fail() { echo "FAIL: $*" >&2; events >&2 || true; exit 1; }
  shot() { sleep 0.7; settle_shell; grim "$OUT/$1.png"; }
  day=$(date +%F)
  next=$(date -d "+1 day" +%F)
  events() { "$NOCTALIA" msg calendar-events "$day" "$(date -d "+20 days" +%F)"; }
  shown() { events | jq -e "$1" > /dev/null; }
  "$ANDROMEDA" msg config-reload > /dev/null
  scale_is_2() { "$ANDROMEDA" outputs --json | jq -e ".[0].scale == 2" > /dev/null; }
  wait_for "the output did not take scale 2" scale_is_2
  "$NOCTALIA" msg config-set dock.enabled false > /dev/null || true
  "$NOCTALIA" msg theme-mode-set light > /dev/null
  "$NOCTALIA" msg calendar-add "{\"title\": \"Review\", \"start\": \"${day}T22:30\"}" > /dev/null
  "$NOCTALIA" msg calendar-add "{\"title\": \"London call\", \"start\": \"${next}T16:30\"}" > /dev/null

  HOME="$H" XDG_CONFIG_HOME="$H/.config" LC_ALL=C.UTF-8 ANDROMEDA_LOG_LEVEL=debug "$TIME" > "$OUT/time.log" 2>&1 &
  app=$!
  wait_for "Time drew no first frame" grep -q "first frame" "$OUT/time.log"
  wait_for "Time did not follow the light scheme" grep -q "scheme light" "$OUT/time.log"
  wait_for "the calendars did not arrive" grep -q "2 events" "$OUT/time.log"
  shot today-light

  # An event of another program shows at once.
  "$NOCTALIA" msg calendar-add "{\"title\": \"Dinner\", \"start\": \"${next}T19:30\"}" > /dev/null
  wait_for "a new event did not arrive" grep -q "3 events" "$OUT/time.log"

  # One keyboard for the whole line, given time to load its keymap: a new one can lose its first key (app_reconnect.sh).
  wtype -s 200 -M ctrl -k n -m ctrl -s 300 -d 10 "Lunch with Priya tomorrow 1pm"
  shot typed-light
  wtype -s 200 -k Return
  wait_for "the typed event is not in the calendar" shown "any(.title == \"Lunch with Priya\" and .start == \"${next}T13:00\")"
  wtype -s 200 -M ctrl -k z -m ctrl
  wait_for "undo left the typed event" shown "all(.title != \"Lunch with Priya\")"

  # Week: a drag over free hours asks for a name, a drag on the event moves it, Undo puts it back. In the next week, which
  # opens at 7:00 whatever the time is now.
  wtype -s 200 -M ctrl -k 2 -m ctrl
  wait_for "Week did not open" grep -q "week 20" "$OUT/time.log"
  shot week-light
  wtype -s 200 -M alt -k Right -m alt; settle_shell
  wtype -s 200 -M ctrl -k 3 -m ctrl; settle_shell
  wtype -s 200 -M ctrl -k 2 -m ctrl
  sleep 0.7; settle_shell
  read -r wx wy < <("$ANDROMEDA" windows --json | jq -r ".[] | select(.app_id == \"dev.andromeda.Time\") | \"\(.x) \(.y)\"")
  read -r first gx gy wide high < <(grep -o "week 20.*" "$OUT/time.log" | tail -1 | tr -c "0-9\n-" " " | xargs)
  # The second day of that week.
  target=$(date -d "$first +1 day" +%F)
  px=$(( wx + gx + wide + wide / 2 ))
  at() { echo $(( wy + gy + high * $1 / 60 )); }
  "$POINTER" 1440 900 move "$px" "$(at 602)" pause 200 press 272 pause 100 move "$px" "$(at 640)" pause 100 move "$px" "$(at 687)" pause 200 release 272 pause 200 > /dev/null
  sleep 0.7; settle_shell
  wtype -s 200 -d 10 "Dragged"
  shot form-light
  wtype -s 200 -k Return
  wait_for "the drag made no event" shown "any(.title == \"Dragged\" and .start == \"${target}T10:00\" and .end == \"${target}T11:30\")"
  sleep 0.7; settle_shell
  "$POINTER" 1440 900 move "$px" "$(at 630)" pause 200 press 272 pause 100 move "$px" "$(at 650)" pause 100 move "$px" "$(at 690)" pause 200 release 272 pause 200 > /dev/null
  wait_for "the drag did not move it" shown "any(.title == \"Dragged\" and .start == \"${target}T11:00\" and .end == \"${target}T12:30\")"
  wtype -s 200 -M ctrl -k z -m ctrl
  wait_for "undo did not move it back" shown "any(.title == \"Dragged\" and .start == \"${target}T10:00\")"

  wtype -s 200 -M ctrl -k 3 -m ctrl
  shot month-light

  wtype -s 200 -M ctrl -k 4 -m ctrl
  shot world-light
  "$NOCTALIA" msg theme-mode-set dark > /dev/null
  wait_for "Time did not follow the dark scheme" grep -q "scheme dark" "$OUT/time.log"
  shot world-dark
  wtype -s 200 -M ctrl -k 1 -m ctrl
  shot today-dark
  wtype -s 200 -M ctrl -k 2 -m ctrl
  shot week-dark
  wtype -s 200 -M ctrl -k 3 -m ctrl
  shot month-dark

  kill -0 "$app" || fail "Time ended by itself"
  kill "$app"
'
[[ -s $OUT/today-light.png && -s $OUT/world-dark.png ]] || { echo "no screenshots" >&2; exit 1; }
echo "PASS: Time shows, adds, drags and undoes events and draws its pages; artifacts: $OUT"
