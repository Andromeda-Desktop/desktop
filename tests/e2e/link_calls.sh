#!/usr/bin/env bash
# Phone calls on the desktop, through the shell, against a real andromeda-linkd, a present headless phone, and a desktop
# MPRIS test player. Proves: a ringing call shows a live activity on the center island with the contact's name, or the
# number when there is no name; its mute and decline buttons (pressed through msg live-activity-action) reach the phone as call-action; the desktop's playing player is
# paused while the call rings or is active and resumed when it is idle; a declined call ends and its live activity goes, and so
# does the call of a phone that leaves;
# D-Bus refuses an unknown action. Every message is validated against link/api/messages.cddl. Writes call-*.png,
# steps.txt, hold.jsonl, player-calls.txt, transcript.jsonl, linkd.log, and noctalia.log to $OUT (default
# ./artifacts/link-calls).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/link-calls}
source "$(dirname "$0")/lib.sh"
LINK_BIN=${LINK_BIN:-$ROOT/link/target/debug}
export POINTER=${POINTER:-$ROOT/compositor/build-debug/tests/pointer-client}
rm -rf "$OUT"
boot_headless 1

with_noctalia '
  BIN='"$LINK_BIN"'
  E2E='"$ROOT"'/tests/e2e
  fail() { echo "FAIL: $*" >&2; exit 1; }
  msg() { "$NOCTALIA" msg "$@" 2>&1 || true; }
  step() { printf "%s\n" "$*" >> "$OUT/steps.txt"; }
  WAIT_S=15
  phone() { "$BIN/andromeda-link-phone" --state "$RUNTIME/phone" --name "E2E Phone" "$@" 2>> "$OUT/phone.log"; }
  activity_is() { [[ $(msg live-activity) == $1 ]]; }
  say() { printf "%s\n" "$*" >&3; }
  phone_saw() { grep -q "$1" "$OUT/hold.jsonl"; }
  player_calls() { [[ $(grep -cx "$1" "$OUT/player-calls.txt" 2> /dev/null) -ge $2 ]]; }
  link() { gdbus call --session -d org.andromeda.Link1 -o /org/andromeda/Link1 -m "org.andromeda.Link1.$1" "${@:2}" 2>&1; }

  XDG_STATE_HOME=$RUNTIME/linkd "$BIN/andromeda-linkd" > "$OUT/linkd.log" 2>&1 &
  wait_for "shell never saw andromeda-linkd" eval "[[ \$(msg link-devices) != *error* ]]"
  PORT=$(python3 -c "import json,sys; print(json.load(open(sys.argv[1]))[\"port\"])" "$RUNTIME/linkd/andromeda-link/devices.json")
  [[ $(msg link-pair) == ok ]] || fail "link-pair"
  wait_for "no pairing window" eval "[[ \$(msg link-pairing) == open\ * ]]"
  read -r _ CODE _ <<< "$(msg link-pairing)"
  phone --transcript "$OUT/transcript.jsonl" pair --code "$CODE" --addr "127.0.0.1:$PORT" >> "$OUT/phone.log" || fail "pairing"
  wait_for "phone not listed" eval "[[ \$(msg link-devices) == *\"E2E Phone\" ]]"
  ID=$(msg link-devices | cut -d" " -f1)

  python3 "$E2E/mpris_test_player.py" "$OUT/player-calls.txt" &
  mkfifo "$RUNTIME/phone.in"
  exec 3<> "$RUNTIME/phone.in"
  RUST_LOG=info "$BIN/andromeda-link-phone" --state "$RUNTIME/phone" --name "E2E Phone" --transcript "$OUT/transcript.jsonl" \
    hold < "$RUNTIME/phone.in" > "$OUT/hold.jsonl" 2>> "$OUT/phone.log" &
  hold=$!
  wait_for "phone never shown connected" eval "[[ \$(msg link-devices) == \"$ID connected E2E Phone\" ]]"
  wait_for "the test player never reached the phone" phone_saw "\"player\":\"e2e\""

  say "call {\"state\":\"ringing\",\"number\":\"+1 555 0100\",\"name\":\"Ada Lovelace\"}"
  wait_for "the playing desktop player was not paused for the call" player_calls Pause 1
  wait_for "the ringing call is not a live activity" activity_is "*Ada Lovelace*|bell-off|phone-off"
  sleep 1 # real time: the island morphs and paints
  grim "$OUT/call-ringing-contact.png"
  [[ $(msg live-activity-action secondary) == ok ]] || fail "Mute ringer"
  wait_for "the phone did not get mute" phone_saw "\"action\":\"mute\",\"desktop\":\"[0-9a-f]*\",\"event\":\"call-action\""
  step "ringing call from Ada Lovelace: live activity with mute and decline, desktop player paused, Mute reached the phone"
  say "call {\"state\":\"active\"}"
  wait_for "the active call has no end button" activity_is "*||phone-off"
  sleep 1
  grim "$OUT/call-active.png"
  # The phone page of Control Center has the call too, and its Hang up reaches the phone.
  # Green alone: in gray, tesseract does not see the white words on the red button.
  hang_up_at() {
    grim "$OUT/call-page.png" &&
      magick "$OUT/call-page.png" -channel G -separate -resize 300% "$OUT/ocr.png" &&
      HANG=$(tesseract "$OUT/ocr.png" - --psm 11 tsv 2> /dev/null | awk "tolower(\$12) == \"hang\" {print int((\$7 + \$9 / 2) / 3), int((\$8 + \$10 / 2) / 3); exit}") &&
      [[ -n $HANG ]]
  }
  msg panel-open control-center detail-phone > /dev/null
  poll_for 10 hang_up_at || fail "the phone page has no Hang up during a call"
  declines() { grep -c "\"action\":\"decline\"" "$OUT/hold.jsonl" || true; }
  before=$(declines)
  "$POINTER" 1280 720 move $HANG pause 300 click 272 pause 200 > /dev/null
  hung_up() { [[ $(declines) -gt $before ]]; }
  wait_for "Hang up did not reach the phone" hung_up
  msg panel-close > /dev/null
  step "active call: the phone page shows it, and Hang up reached the phone"
  say "call {\"state\":\"idle\"}"
  wait_for "the desktop player was not resumed after the call" player_calls Play 1
  step "call answered then ended: desktop player resumed"

  say "call {\"state\":\"ringing\",\"number\":\"+1 555 0199\"}"
  wait_for "the desktop player was not paused for the second call" player_calls Pause 2
  wait_for "the second ringing call is not a live activity" activity_is "*+1 555 0199*|bell-off|phone-off"
  sleep 1 # real time: the island morphs and paints
  grim "$OUT/call-ringing-number.png"
  [[ $(msg live-activity-action primary) == ok ]] || fail "Decline"
  declined_again() { [[ $(declines) -gt $((before + 1)) ]]; }
  wait_for "the phone did not get decline" declined_again
  wait_for "the declined call did not end the pause" player_calls Play 2
  wait_for "the declined call left its live activity" activity_is none
  sleep 1 # real time: the island collapses
  grim "$OUT/call-declined.png"
  step "ringing call from a number without a contact: Decline ended it, live activity gone, player resumed"

  OUTPUT=$(link CallAction "$ID" transfer) && fail "an unknown call action was sent"
  [[ $OUTPUT == *Error.Rejected* ]] || fail "unknown call action: $OUTPUT"
  step "dbus: an unknown call action is rejected"

  say "call {\"state\":\"ringing\",\"number\":\"+1 555 0123\"}"
  wait_for "the last ringing call is not a live activity" activity_is "*+1 555 0123*|bell-off|phone-off"
  kill "$hold"
  wait "$hold" || true
  wait_for "the call stayed on the island after its phone left" activity_is none
  step "phone gone during a call: live activity gone"
'
cat "$OUT/steps.txt"
BIN=${LINK_BIN:-$ROOT/link/target/debug}
"$BIN/andromeda-link-phone" check-transcript "$ROOT/link/api/messages.cddl" "$OUT/transcript.jsonl" \
  | tee "$OUT/transcript-check.json" || { echo "FAIL: the transcript violates the schema" >&2; exit 1; }
for shot in call-ringing-contact call-active call-ringing-number call-declined; do
  [[ -s $OUT/$shot.png ]] || { echo "FAIL: no $shot.png" >&2; exit 1; }
done
echo "PASS; artifacts: $OUT"
