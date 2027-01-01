#!/usr/bin/env bash
# A click on a notification without a default action brings its app's window forward, from its banner and from its card
# in the notification center, and the center closes. Every step waits on state with a timeout. Shots go to $OUT
# (default ./artifacts/notification-opens-app).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/notification-opens-app}
source "$(dirname "$0")/lib.sh"
mkdir -p "$OUT"
export OUT POINTER=$ROOT/compositor/build-debug/tests/pointer-client
boot_headless 1

with_noctalia '
  fail() { echo "FAIL: $*" >&2; "$ANDROMEDA" windows --json; "$NOCTALIA" msg panel-state; exit 1; }
  focused() { "$ANDROMEDA" windows --json | jq -e --arg id "$1" "[..|objects|select(.app_id?==\$id and .focused==true)]|length>0" > /dev/null; }
  terminal() { foot --config=/dev/null --app-id="$1" --title="$1" sh -c "sleep 120" > "$OUT/$1.log" 2>&1 & }
  # A pointer that stays: the shell binds one after it appears, so a click from a client of its own can come first and be lost.
  "$POINTER" 1280 720 pause 300000 > /dev/null 2>&1 &
  poll_for 5 grep -q "pointer: bound" "$OUT/noctalia.log" || fail "the shell did not bind the held pointer"
  terminal mailer
  poll_for 10 focused mailer || fail "the app has no window"
  terminal decoy
  poll_for 10 focused decoy || fail "the other window is not in front"

  # Its banner.
  grim "$OUT/0-before.png"
  notify-send -t 0 -a Mailer -c im.received -h string:desktop-entry:mailer "New mail" "from Sita"
  bannered() { grim "$OUT/now.png"; ! cmp -s "$OUT/0-before.png" "$OUT/now.png"; }
  poll_for 5 bannered || fail "the banner did not show"
  stable_grim "$OUT/1-banner.png"
  "$POINTER" 1280 720 move 1060 90 > /dev/null
  "$POINTER" 1280 720 move 1060 90 click 272 > /dev/null
  poll_for 5 focused mailer || fail "a click on the banner did not bring its app forward"

  # Its card.
  terminal decoy2
  poll_for 10 focused decoy2 || fail "the other window is not in front again"
  "$NOCTALIA" msg panel-open notification-center > /dev/null
  stable_grim "$OUT/2-center.png"
  read -r cx cy < <("$ANDROMEDA" layers --json | jq -r "[.[] | select(.namespace == \"andromeda-panel\" and .mapped)][0] | \"\(.x + (.w / 2 | floor)) \(.y + 115)\"")
  "$POINTER" 1280 720 move "$cx" "$cy" > /dev/null
  "$POINTER" 1280 720 move "$cx" "$cy" click 272 > /dev/null
  poll_for 5 focused mailer || fail "a click on the card did not bring its app forward"
  closed() { [[ $("$NOCTALIA" msg panel-state) == none ]]; }
  poll_for 5 closed || fail "the notification center stayed open"
  echo PASS
'
