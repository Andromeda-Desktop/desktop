#!/usr/bin/env bash
# Quick Share through the shell against a real andromeda-linkd on the test bus: quickshare-visible turns it on; a file sent by our Quick Share sender
# raises an offer notification with the sender and PIN, and nothing is saved until its Accept button is pressed; then
# the file is in XDG_DOWNLOAD_DIR and a "Files from" notification offers Open and Show in folder. Sending the other
# way, quickshare-nearby finds a receiver and quickshare-send delivers a file to it with a "Sent to" notification. While visible the
# daemon advertises on the host's LAN for the few seconds the test runs. Writes offer.png,
# received.png, sent.png, steps.txt, linkd.log, send.log to $OUT (default ./artifacts/quickshare-shell).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/quickshare-shell}
source "$(dirname "$0")/lib.sh"
LINK_BIN=${LINK_BIN:-$ROOT/link/target/debug}
export ANDROMEDA_LOG_LEVEL=debug
boot_headless 1
rm -f "$OUT"/*.png "$OUT/steps.txt" "$OUT/send.log"
mkdir -p "$RUNTIME/home/.config" "$RUNTIME/home/Incoming"
echo 'XDG_DOWNLOAD_DIR="$HOME/Incoming"' > "$RUNTIME/home/.config/user-dirs.dirs"
head -c 3000000 /dev/urandom > "$RUNTIME/photo.jpg"

with_noctalia '
  BIN='"$LINK_BIN"'
  fail() { echo "FAIL: $*" >&2; exit 1; }
  msg() { "$NOCTALIA" msg "$@" 2>&1 || true; }
  step() { printf "%s\n" "$*" >> "$OUT/steps.txt"; }
  # Only the place of the toast under the clock: light text on dark glass, read as dark text on light.
  ocr() { magick "$1" -crop 420x150+430+45 +repage -colorspace Gray -negate -resize 300% png:- | tesseract - - --psm 6 2> /dev/null; }

  XDG_STATE_HOME=$RUNTIME/linkd "$BIN/andromeda-linkd" > "$OUT/linkd.log" 2>&1 &
  wait_for "shell never saw Quick Share" eval "[[ \$(msg quickshare-visible) == off ]]"
  [[ $(msg quickshare-visible on) == on ]] || fail "quickshare-visible on refused"
  wait_for "visibility did not reach the shell" eval "[[ \$(msg quickshare-visible) == on ]]"
  step "visible: $(msg quickshare-visible)"

  "$BIN/andromeda-quickshare" --name "Test Phone" send --addr 127.0.0.1:4718 "$RUNTIME/photo.jpg" \
    > "$RUNTIME/send.jsonl" 2>> "$OUT/send.log" &
  SENDER=$!
  wait_for "no connection reached the daemon" grep -q "quick share: connection" "$OUT/linkd.log"
  # shown NAME TEXT: takes $OUT/NAME.png and reads TEXT in it. The text of a toast fades in after its card.
  shown() { grim "$OUT/$1.png" && ocr "$OUT/$1.png" > "$OUT/$1.txt" && grep -q "$2" "$OUT/$1.txt"; }
  # arrived COUNT: a toast that arrives during a screen capture hides its text, so the first picture waits for this.
  arrived() { log_since "$OUT/noctalia.log" 0 "notification added .* from=\"Quick Share\"" "$1"; }
  wait_for "the shell got no offer" arrived 1
  wait_for "no offer notification" shown offer "Test Phone wants to share"
  PIN=$(sed -n "s/.*\"pin\":\"\([0-9]*\)\".*/\1/p" "$RUNTIME/send.jsonl")
  [[ -n $PIN ]] || fail "the sender names no PIN"
  wait_for "the notification does not show the sender PIN $PIN" shown offer "PIN $PIN"
  [[ -z $(ls -A "$RUNTIME/home/Incoming") ]] || fail "bytes saved before Accept"
  step "offer shown with PIN $PIN"

  [[ $(msg notification-invoke-latest accept) == ok ]] || fail "could not press Accept"
  wait "$SENDER" || fail "the sender failed after Accept"
  cmp -s "$RUNTIME/photo.jpg" "$RUNTIME/home/Incoming/photo.jpg" || fail "saved file differs"
  wait_for "the shell did not hear of the received file" arrived 2
  wait_for "no received notification" shown received "Files from Test Phone"
  step "accepted and saved; result notification shown"
  # The island shows one toast at a time, and the result toast with actions stays until it is cleared.
  msg notification-clear-active > /dev/null

  mkdir -p "$RUNTIME/nearby-in"
  "$BIN/andromeda-quickshare" --name "Nearby Phone" receive --dir "$RUNTIME/nearby-in" --port 47310 --consent accept \
    > "$RUNTIME/nearby.jsonl" 2>> "$OUT/send.log" &
  [[ $(msg quickshare-nearby on) == ok ]] || fail "quickshare-nearby on refused"
  wait_for "the shell never listed the nearby receiver" eval "msg quickshare-nearby | grep -q \"Nearby Phone\""
  PEER=$(msg quickshare-nearby | grep "Nearby Phone" | cut -d" " -f1)
  [[ $(msg quickshare-send "$PEER" "$RUNTIME/photo.jpg") == ok ]] || fail "quickshare-send refused"
  wait_for "the nearby phone did not get the file" test -f "$RUNTIME/nearby-in/photo.jpg"
  cmp -s "$RUNTIME/photo.jpg" "$RUNTIME/nearby-in/photo.jpg" || fail "the sent file differs"
  wait_for "the shell did not hear of the sent file" arrived 3
  wait_for "no sent notification" shown sent "Sent to Nearby Phone"
  msg quickshare-nearby off > /dev/null
  step "sent to a nearby receiver found by discovery; sent notification shown"
'
cat "$OUT/steps.txt"
echo "PASS; artifacts: $OUT"
