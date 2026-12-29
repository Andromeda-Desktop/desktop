#!/usr/bin/env bash
# harness: alone
# A change a client commits while the render thread still holds the frame before it is not in that frame: once the frame
# is shown, another one follows with the change, also when both cover the same place and nothing else moves.
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"

readonly CLIENT="${ANDROMEDA_SUBSURFACE_CLIENT:-./build-debug/tests/subsurface-client}"
readonly LOG="$ANDROMEDA_RUNTIME_DIR/late.log" FIFO="$ANDROMEDA_RUNTIME_DIR/late.fifo"

printf '\n[animation]\nenabled = false\n' >> "$ANDROMEDA_CONFIG"
"$ANDROMEDA" msg config-reload > /dev/null
commits() { "$ANDROMEDA" output-commits --json | jq -r '."HEADLESS-1" // .ok."HEADLESS-1"'; }
committed() { (($(commits) >= $1)); }

mkfifo "$FIFO"
exec {commands}<> "$FIFO"
CHILD_ON_STDIN=1 CHILD_BELOW=1 CHILD_COLOR=0xFF101010 "$CLIENT" late <&"$commands" > "$LOG" 2>&1 &
await_lines "$LOG" mapped 1
"$ANDROMEDA" settle

before=$(commits)
# The first held frame lets the next one take the client's first change and a hold of its own.
"$ANDROMEDA" stall-submit 800 > /dev/null
sleep 0.2 # real time: that frame is with the render thread, so the next hold is for the frame after it
printf c >&"$commands"
await_lines "$LOG" child-committed 1
"$ANDROMEDA" stall-submit 1200 > /dev/null
await_until 100 0.02 committed $((before + 1)) || { echo "the first held frame was never shown"; exit 1; }
sleep 0.3 # real time: the frame with the first change is with the render thread
# The main loop finds the second change and the end of the held frame together: no frame request comes in between.
"$ANDROMEDA" stall-loop 1700 > /dev/null &
loop=$!
sleep 0.3 # real time: the main loop is blocked
printf w >&"$commands"
sleep 0.5 # real time: the client has sent the change; it reports it only once the main loop answers
grep -q child-white "$LOG" && { echo "the main loop was free when the second change came: nothing is proven"; exit 1; }
wait "$loop"
await_lines "$LOG" child-white 1
await_until 60 0.05 committed $((before + 3)) || {
  echo "the change behind the held frame was never drawn: $(($(commits) - before)) commits, want 3"
  exit 1
}

"$ANDROMEDA" settle
read -r x y w h < <("$ANDROMEDA" windows --json | jq -r '.[] | select(.title == "late") | "\(.x) \(.y) \(.w) \(.h)"')
grim "$ANDROMEDA_RUNTIME_DIR/late.png"
read -r r g b < <("$ANDROMEDA_PIXEL_PROBE" "$ANDROMEDA_RUNTIME_DIR/late.png" pixel $((x + w / 2)) $((y + h / 2)))
((r > 240 && g > 240 && b > 240)) || { echo "the window shows $r $g $b, want white"; exit 1; }
echo "a change behind a held frame was drawn with the frame after it"
