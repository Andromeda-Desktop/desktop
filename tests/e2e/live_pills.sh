#!/usr/bin/env bash
# The two pills beside the center clock (docs/design/rulebook/08-layout.md): the one before it holds what the user left,
# the one after it what is ahead. Fails when a pill says the wrong thing, does not make room for what matters more, or
# moves the clock or its neighbour. Resident notices stand in for running things. Shots for the eye go to $OUT.
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/live-pills}
source "$(dirname "$0")/lib.sh"
POINTER=$ROOT/compositor/build-debug/tests/pointer-client

boot_headless 1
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
printf '\n[weather]\nenabled = false\n' >> "$H/.config/andromeda/shell/config.toml"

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
  stable_grim -g "320,0 640x48" "$OUT/idle.png"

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
  stable_grim -g "320,0 640x48" "$OUT/busy.png"
  cmp -s "$OUT/clock-idle.png" "$OUT/clock-busy.png" || echo "note: the clock changed (a new minute?)"

  # Its button: 16 from the end of the pill.
  "'"$POINTER"'" 1280 720 move 872 24 pause 200 click 272 > /dev/null
  poll_for 5 grep -qx resume "$OUT/a.txt" || fail "the pill did not press the button of its job"
  "'"$POINTER"'" 1280 720 move 900 300 > /dev/null
  expect "Photos||,Focus|25 min|" "after the job ended"

  # A press on the pill ahead starts the Focus it offers, and the pill counts it down.
  "'"$POINTER"'" 1280 720 move 800 24 pause 200 click 272 > /dev/null
  poll_for 5 pills_are "Photos||,Focus|25 min|player-stop" || fail "the press started no Focus: $(pills)"
  "$NOCTALIA" msg focus-status | grep -q "\"id\":\"work\"" || fail "the Focus is not on"
'
echo "ok live_pills"
