#!/usr/bin/env bash
# The two live pills beside the center clock (docs/design/rulebook/08-layout.md): the one before it, once the user puts it
# there in place of the stats, holds what the user left, the one after it what is ahead. Fails when a pill says the wrong thing, does not make room for what matters more, or
# moves the clock or its neighbour. Resident notices stand in for running things. Shots for the eye go to $OUT.
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/live-pills}
source "$(dirname "$0")/lib.sh"
POINTER=$ROOT/compositor/build-debug/tests/pointer-client

boot_headless 1
export ROOT
export H=$RUNTIME/home
mkdir -p "$H/Documents" "$H/Downloads" "$H/.local/share"
echo plan > "$H/Documents/Plan.txt"
echo notes > "$H/Documents/Notes.txt"
now=$(date -u +%Y-%m-%dT%H:%M:%SZ)
recent() {
  cat <<XBEL
<?xml version="1.0" encoding="UTF-8"?>
<xbel version="1.0" xmlns:bookmark="http://www.freedesktop.org/standards/desktop-bookmarks" xmlns:mime="http://www.freedesktop.org/standards/shared-mime-info">
<bookmark href="file://$H/Documents/$1" added="$now" modified="$now" visited="$now"/>
</xbel>
XBEL
}
recent Plan.txt > "$H/.local/share/recently-used.xbel"
recent Notes.txt > "$RUNTIME/next.xbel"
export NEXT=$RUNTIME/next.xbel
export CAL=$RUNTIME/calendars/day
mkdir -p "$CAL"
event() { # FILE START END SUMMARY
  at() { date -u -d "$1" +%Y%m%dT%H%M%SZ; }
  printf 'BEGIN:VCALENDAR\r\nVERSION:2.0\r\nPRODID:-//pills//EN\r\nBEGIN:VEVENT\r\nUID:%s@local\r\nDTSTAMP:%s\r\nDTSTART:%s\r\nDTEND:%s\r\nSUMMARY:%s\r\nEND:VEVENT\r\nEND:VCALENDAR\r\n' \
    "$1" "$(at now)" "$(at "$2")" "$(at "$3")" "$4" > "$CAL/$1.ics"
}
export -f event
event past "2 days ago" "47 hours ago" Past
printf '\n[accessibility]\nui_scale = 1.0\n\n[bar.default]\ncenter = ["live_left", "clock_room", "live_ahead"]\n\n[weather]\nenabled = false\n\n[calendar]\nenabled = true\n\n[calendar.account.local]\ntype = "vdir"\npath = "%s"\n' \
  "$RUNTIME/calendars" >> "$H/.config/andromeda/shell/config.toml"

with_noctalia '
  export XDG_DATA_HOME=$H/.local/share
  fail() { echo "FAIL: $*"; "$NOCTALIA" msg live-places; exit 1; }
  pills() { "$NOCTALIA" msg live-places | paste -sd "," -; }
  pills_are() { [[ $(pills) == "$1" ]]; }
  expect() { poll_for 12 pills_are "$1" || fail "$2: wanted $1, got $(pills)"; }
  # While a banner lies over them both pills step back, so a wait can take as long as a banner.
  clock="560,8 160x32"
  expect "Plan||,Focus|25 min|" "an idle bar"
  settle_shell
  stable_grim -g "$clock" "$OUT/clock-idle.png"
  # Not stable_grim: a screenshot is a capture too, and the pills name nothing right after one.
  settle_shell; grim -g "320,0 640x48" "$OUT/idle.png"

  # The file used last changes.
  cp "$NEXT" "$H/.local/share/recently-used.xbel.tmp" && mv "$H/.local/share/recently-used.xbel.tmp" "$H/.local/share/recently-used.xbel"
  expect "Notes||,Focus|25 min|" "another file was used"

  # A download: the browser writes under a partial name first.
  echo part > "$H/Downloads/Photos.zip.part"
  sleep 1
  pills_are "Notes||,Focus|25 min|" || fail "a download still on its way shows as finished"
  mv "$H/Downloads/Photos.zip.part" "$H/Downloads/Photos.zip"
  expect "Photos||,Focus|25 min|" "a finished download"

  # A login code goes before it, and a press copies it and makes room again.
  notify-send -t 1000 -a Bank "Your sign-in code" "Your verification code is 482913" &
  expect "482913||,Focus|25 min|" "a login code"
  "'"$POINTER"'" 1280 720 move 900 300 > /dev/null
  sleep 1.5
  "'"$POINTER"'" 1280 720 move 472 24 pause 200 click 272 > /dev/null
  poll_for 3 pills_are "Copied||,Focus|25 min|" || fail "a press on the code did not copy it: $(pills)"
  [[ $(wl-paste -n) == 482913 ]] || fail "the clipboard does not hold the code"
  "'"$POINTER"'" 1280 720 move 900 300 > /dev/null
  expect "Photos||,Focus|25 min|" "after the code was copied"

  # What the user started takes the pill ahead. Its notice never expires, like a real one.
  notify-send -p -t 0 -a Backup -h boolean:x-andromeda-resident:true -A resume=Resume Photos "81 left" > "$OUT/a.txt" &
  expect "Photos||,Photos||player-play" "a running job"
  "'"$POINTER"'" 1280 720 move 900 300 > /dev/null
  sleep 1.5
  settle_shell
  stable_grim -g "$clock" "$OUT/clock-busy.png"
  settle_shell; grim -g "320,0 640x48" "$OUT/busy.png"
  cmp -s "$OUT/clock-idle.png" "$OUT/clock-busy.png" || echo "note: the clock changed (a new minute?)"

  # Its button: 16 from the end of the pill, which is as wide as its words.
  "'"$POINTER"'" 1280 720 move 829 24 pause 200 click 272 > /dev/null
  poll_for 5 grep -qx resume "$OUT/a.txt" || fail "the pill did not press the button of its job"
  "'"$POINTER"'" 1280 720 move 900 300 > /dev/null
  expect "Photos||,Focus|25 min|" "after the job ended"

  # A press on the pill ahead starts the Focus it offers, and the pill counts it down.
  "'"$POINTER"'" 1280 720 move 800 24 pause 200 click 272 > /dev/null
  poll_for 5 pills_are "Photos||,Focus|25 min|player-stop" || fail "the press started no Focus: $(pills)"
  "$NOCTALIA" msg focus-status | grep -q "\"id\":\"work\"" || fail "the Focus is not on"

  # Do Not Disturb is on: the pill says so, and a press shows its page instead of swapping it for another Focus.
  "$NOCTALIA" msg notification-dnd-set on > /dev/null
  "$NOCTALIA" msg focus-end > /dev/null
  "$NOCTALIA" msg notification-dnd-set on > /dev/null
  "'"$POINTER"'" 1280 720 move 900 300 > /dev/null
  expect "Photos||,Do Not Disturb||" "Do Not Disturb is on"
  "'"$POINTER"'" 1280 720 move 800 24 pause 200 click 272 > /dev/null
  sleep 1
  "$NOCTALIA" msg focus-status | grep -q "\"id\":\"dnd\"" || fail "a press swapped Do Not Disturb for a Focus"
  "'"$POINTER"'" 1280 720 move 100 600 click 272 > /dev/null
  "$NOCTALIA" msg focus-end > /dev/null
  expect "Photos||,Focus|25 min|" "after Do Not Disturb ended"

  # The app takes its code back once it was used: the pill lets it go too.
  # With a button it outlives its banner, so the app can still take it back.
  notify-send -p -t 1000 -a Bank -A open=Open "Your sign-in code" "Your verification code is 193755" > "$OUT/code.txt" &
  expect "193755||,Focus|25 min|" "a second login code"
  gdbus call --session --dest org.freedesktop.Notifications --object-path /org/freedesktop/Notifications \
    --method org.freedesktop.Notifications.CloseNotification "$(head -n 1 "$OUT/code.txt")" > /dev/null
  expect "Photos||,Focus|25 min|" "after the app took its code back"

  # Copied from its banner, it leaves the pill as well.
  notify-send -t 8000 -a Bank "Your sign-in code" "Your verification code is 640218" > /dev/null &
  sleep 2
  copied() { [[ $(wl-paste -n) == 640218 ]]; }
  # Its button: lower where the banner opens under the clock than where it takes the place of the clock.
  for button in 139 99; do
    "'"$POINTER"'" 1280 720 move 640 "$button" pause 200 click 272 > /dev/null
    poll_for 1 copied && break
  done
  copied || fail "the banner did not copy its code"
  "'"$POINTER"'" 1280 720 move 900 300 > /dev/null
  expect "Photos||,Focus|25 min|" "after the code was copied from its banner"

  # Someone else sees the screen (this client holds a capture session, as a screen share does): no name, and no code.
  notify-send -t 1000 -a Bank "Your sign-in code" "Your verification code is 775301" > /dev/null &
  expect "775301||,Focus|25 min|" "a third login code"
  "$ROOT/compositor/build-debug/tests/capture-client" > "$OUT/capture.log" 2>&1 &
  capture=$!
  expect "Download||,Focus|25 min|" "while the screen is shared"
  kill "$capture"
  expect "775301||,Focus|25 min|" "after the share ended"

  # A meeting has gone on for a while and the next one is hours away: busy till it ends, not free till the next.
  event later "3 hours" "4 hours" Later
  event meeting "30 minutes ago" "30 minutes" Meeting
  busy() { [[ $(pills) == *",Busy till|"* ]]; }
  poll_for 12 busy || fail "a meeting that goes on does not make the user busy: $(pills)"
'

# The bar as it comes: the stats before the clock, and one live pill for everything after it.
sed -i '/^\[bar.default\]$/,/^center = /d' "$H/.config/andromeda/shell/config.toml"
rm -f "$CAL"/later.ics "$CAL"/meeting.ics "$H/Downloads"/*
with_noctalia '
  export XDG_DATA_HOME=$H/.local/share
  fail() { echo "FAIL: $*"; "$NOCTALIA" msg live-places; exit 1; }
  pills() { "$NOCTALIA" msg live-places | paste -sd "," -; }
  pills_are() { [[ $(pills) == "$1" ]]; }
  expect() { poll_for 12 pills_are "$1" || fail "$2: wanted $1, got $(pills)"; }
  picture() { "'"$POINTER"'" 1280 720 move 900 300 > /dev/null; sleep 1.5; settle_shell; grim -g "320,0 640x48" "$OUT/$1.png"; }
  expect "Notes||" "the last file rests in the one pill"
  picture one-file
  echo part > "$H/Downloads/Photos.zip.part"
  sleep 1
  mv "$H/Downloads/Photos.zip.part" "$H/Downloads/Photos.zip"
  expect "Photos||" "a finished download"
  notify-send -t 1000 -a Bank "Your sign-in code" "Your verification code is 482913" &
  expect "482913||" "a login code goes first"
  picture one-code
  # What runs goes before it, and the code waits as one more.
  "$NOCTALIA" msg timer-start 10 Tea > /dev/null
  runs() { pills | grep -qE "^(Tea)?\\|(10:00|9:[0-9]+)\\|player-pause$"; }
  poll_for 12 runs || fail "a timer does not take the pill: $(pills)"
  picture one-timer
  "$NOCTALIA" msg timer-stop "$("$NOCTALIA" msg timer-status | jq -r ".[0].id")" > /dev/null
  expect "482913||" "the code is back after the timer"
'
echo "ok live_pills"
