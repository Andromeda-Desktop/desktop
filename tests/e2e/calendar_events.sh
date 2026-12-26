#!/usr/bin/env bash
# Events on this computer through the running shell: the first one makes its calendar, a series changes from one day
# on, undo takes that back, and the clock's calendar lists the event.
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/calendar-events}
source "$(dirname "$0")/lib.sh"
export LC_ALL=C TZ=UTC
boot_headless 1

with_noctalia '
  fail() { echo "FAIL: $*" >&2; "$NOCTALIA" msg calendar-events "$day" "$end" >&2; exit 1; }
  day=$(date +%F)
  second=$(date -d "+7 days" +%F)
  end=$(date -d "+28 days" +%F)
  events() { "$NOCTALIA" msg calendar-events "$day" "$end"; }
  shown() { events | jq -e "$1" > /dev/null; }

  id=$("$NOCTALIA" msg calendar-add "{\"title\": \"Review\", \"start\": \"${day}T16:00\", \"rule\": \"FREQ=WEEKLY\"}")
  [[ $id == "ok: "* ]] || fail "calendar-add: $id"
  id=${id#ok: }
  wait_for "the series does not show" shown "map(.title) == [\"Review\", \"Review\", \"Review\", \"Review\"]"
  [[ $(cat "$RUNTIME/home/.local/share/calendars/personal/displayname") == Personal ]] || fail "no Personal calendar"
  "$NOCTALIA" msg calendar-list | jq -e "length == 1 and .[0].name == \"Personal\"" > /dev/null || fail "calendar-list"

  "$NOCTALIA" msg panel-open calendar > /dev/null
  sleep 1 # real time: the sheet opens and paints
  grim "$OUT/calendar.png"
  "$NOCTALIA" msg panel-close > /dev/null

  occurrence=$(events | jq ".[1].occurrence")
  answer=$("$NOCTALIA" msg calendar-change \
    "{\"id\": \"$id\", \"occurrence\": $occurrence, \"scope\": \"later\", \"title\": \"Planning\", \"start\": \"${second}T17:30\"}")
  [[ $answer == "ok: "* ]] || fail "calendar-change: $answer"
  # The answer comes once the change shows.
  shown "map(.title) == [\"Review\", \"Planning\", \"Planning\", \"Planning\"]" || fail "the later events did not change"
  shown ".[1].start == \"${second}T17:30\" and .[1].end == \"${second}T18:30\"" || fail "wrong time"

  [[ $("$NOCTALIA" msg calendar-undo) == ok ]] || fail "calendar-undo"
  shown "map(.title) == [\"Review\", \"Review\", \"Review\", \"Review\"]" || fail "undo left a change"
  [[ $("$NOCTALIA" msg calendar-remove "{\"id\": \"$id\", \"occurrence\": $occurrence}") == "ok: $id" ]] || fail "calendar-remove"
  shown "length == 3" || fail "the event is still there"
  [[ $("$NOCTALIA" msg calendar-remove "{\"id\": \"$id\", \"occurrence\": 5}" 2>&1 || true) == error:* ]] || fail "removed nothing"
  [[ $("$NOCTALIA" msg calendar-add "{\"title\": \"x\", \"start\": \"tomorrow\"}" 2>&1 || true) == error:* ]] || fail "took a bad time"
'
[[ -s $OUT/calendar.png ]] || { echo "no screenshot" >&2; exit 1; }
echo "PASS: add, change from one day on, undo and remove; artifacts: $OUT"
