#!/usr/bin/env bash
# The Mirror page of the Link app (andromeda-link-app) mirrors inside the page: against a private andromeda-linkd and the
# headless phone, which streams an H.264 file of SMPTE bars as the app streams its encoder's output. Proves:
# 1. Opening the Mirror page shows the bars inside the page, with no other window.
# 2. A click on the picture reaches the phone as a tap at that point, a drag as a swipe, and typed text as text.
# 3. Stop tells the phone to stop.
# Writes screen-idle.png, screen-live.png, screen-stopped.png, steps.txt, hold.jsonl, linkd.log, app.log to $OUT
# (default ./artifacts/link-desk-mirror).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/link-desk-mirror}
source "$(dirname "$0")/lib.sh"
LINK_BIN=${LINK_BIN:-$ROOT/link/target/debug}
LINK_APP=${LINK_APP:-$ROOT/link/target/window/window/andromeda-link-app}
[[ -x $LINK_APP ]] || { echo "SKIP: no libdesk-built Link window at $LINK_APP"; exit 77; }
POINTER=$ROOT/compositor/build-debug/tests/pointer-client
boot_headless 1
rm -f "$OUT"/*.png "$OUT/steps.txt" "$OUT/hold.jsonl" "$OUT/app.log"

gst-launch-1.0 -q videotestsrc num-buffers=60 pattern=smpte \
  ! video/x-raw,width=720,height=1280,framerate=30/1 ! x264enc tune=zerolatency key-int-max=30 aud=true \
  ! video/x-h264,stream-format=byte-stream,profile=baseline ! filesink location="$RUNTIME/bars.h264"

BEFORE_NOCTALIA=start_a11y_bus with_noctalia '
  BIN='"$LINK_BIN"'
  LINK_APP='"$LINK_APP"'
  POINTER='"$POINTER"'
  fail() { grim "$OUT/fail.png" || true; echo "FAIL: $*" >&2; exit 1; }
  step() { printf "%s\n" "$*" | tee -a "$OUT/steps.txt"; }
  source "$A11Y_DIR/link_window.inc"
  WAIT_S=20
  link() { gdbus call --session -d org.andromeda.Link1 -o /org/andromeda/Link1 -m "org.andromeda.Link1.$1" "${@:2}"; }
  shot() { sleep 1.5; grim "$OUT/$1.png"; } # real time: the window repaints
  click() { "$POINTER" 1280 720 move "$1" "$2" click 272 > /dev/null; }

  XDG_STATE_HOME=$RUNTIME/linkd "$BIN/andromeda-linkd" > "$OUT/linkd.log" 2>&1 &
  poll_for 5 link CancelPairing > /dev/null 2>&1 || true
  PORT=$(python3 -c "import json,sys; print(json.load(open(sys.argv[1]))[\"port\"])" "$RUNTIME/linkd/andromeda-link/devices.json")
  CODE=$(link StartPairing | sed -E "s/^\(.([0-9]+)., .*/\1/")
  "$BIN/andromeda-link-phone" --state "$RUNTIME/phone" --name "OnePlus 12" pair --code "$CODE" --addr "127.0.0.1:$PORT" \
    > /dev/null 2>> "$OUT/phone.log" || fail "pairing"
  ID=$(python3 -c "import json,sys; print(json.load(open(sys.argv[1]))[\"peers\"][0][\"id\"])" "$RUNTIME/linkd/andromeda-link/devices.json")
  link SetGrant "$ID" screen true > /dev/null
  python3 -c "import json,sys; s=json.load(open(sys.argv[1])); s[\"peers\"][0].setdefault(\"grants\", {})[\"screen\"]=True; json.dump(s, open(sys.argv[1], \"w\"))" "$RUNTIME/phone/devices.json"
  "$BIN/andromeda-link-phone" --state "$RUNTIME/phone" --name "OnePlus 12" --mirror-file "$RUNTIME/bars.h264" \
    --mirror-size 720x1280 hold > "$OUT/hold.jsonl" 2>> "$OUT/phone.log" &
  wait_for "the phone never connected" grep -q "\"event\":\"connected\"" "$OUT/hold.jsonl"

  "$LINK_APP" >> "$OUT/app.log" 2>&1 &
  APP=$!
  WAIT_S=10 wait_for "the Link window did not map" link_geometry
  shot screen-idle
  view mirror
  wait_for "the mirror never started" grep -q "mirroring at" "$OUT/linkd.log"
  shot screen-live
  [[ -z $(pgrep -P "$APP" || true) ]] || fail "the app started a separate mirror: $(pgrep -a -P "$APP")"
  frame() {
    link_geometry && grim "$OUT/screen-live.png" &&
      python3 -I "$A11Y_DIR/link_mirror_frame.py" "$OUT/screen-live.png" "$WX" "$WY" "$WW" "$WH" > "$OUT/frame.txt"
  }
  # Daemon acceptance precedes the first decoded frame. Wait on the actual window pixels.
  WAIT_S=10 wait_for "SMPTE bars did not appear inside the Link window" frame
  read -r vx vy vw vh < "$OUT/frame.txt"
  step "live: yellow and blue SMPTE bars inside the page at ${vw}x${vh}+${vx}+${vy}"
  X=$((vx + vw/2))
  click "$X" $((vy + vh/2))
  "$POINTER" 1280 720 move "$X" $((vy + 85*vh/100)) press 272 move "$X" $((vy + 67*vh/100)) \
    move "$X" $((vy + 40*vh/100)) move "$X" $((vy + 15*vh/100)) release 272 > /dev/null
  "$POINTER" 1280 720 move "$X" $((vy + vh/2)) notch 1 > /dev/null
  wtype -s 300 hi
  got_text() { jq -se --arg expected hi "[.[] | select(.event == \"mirror-input\" and .action == \"text\") | .text] | join(\"\") == \$expected" "$OUT/hold.jsonl" > /dev/null; }
  wait_for "the typed text did not reach the phone after pointer input" got_text
  grep "\"event\":\"mirror-input\"" "$OUT/hold.jsonl" > "$OUT/input.jsonl"
  python3 - "$OUT/input.jsonl" <<PY || fail "the phone got other input: $(cat "$OUT/input.jsonl")"
import json, sys
got = [json.loads(line) for line in open(sys.argv[1])]
# Raw touch since 68b5148: a click is down + up in place, a drag is down, moves, up; a wheel notch is one wheel event.
downs = [e for e in got if e["action"] == "touch-down"]
ups = [e for e in got if e["action"] == "touch-up"]
wheel = next(e for e in got if e["action"] == "wheel")
tap, swipe_down, swipe_up = downs[0], downs[1], ups[1]
assert abs(tap["x"] - 5000) < 150 and abs(tap["y"] - 5000) < 150, tap
assert abs(ups[0]["y"] - tap["y"]) < 50, ups[0]
assert abs(swipe_down["x"] - 5000) < 150 and swipe_down["y"] > 7500 and swipe_up["y"] < 2000, (swipe_down, swipe_up)
assert wheel["y2"] > 0, wheel
assert "".join(e["text"] for e in got if e["action"] == "text") == "hi", got
PY
  step "input: a tap, a drag, a wheel notch, and typed text reach the phone: $(tr -d "\n" < "$OUT/input.jsonl" | head -c 400)"

  link_control "push button" "Stop mirroring"
  wait_for "Stop did not stop the phone" grep -q "\"event\":\"mirror-stop\".*viewer closed" "$OUT/hold.jsonl"
  shot screen-stopped
  step "stopped: Stop ended the phone stream"
'
