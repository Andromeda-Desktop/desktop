#!/usr/bin/env bash
# Window capture outlives the renderer it began with: a running session keeps delivering frames, and an idle window's
# cached source captures it again once its client has redrawn.
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"

readonly LOG="$ANDROMEDA_RUNTIME_DIR/capture.log" IMAGE="$ANDROMEDA_RUNTIME_DIR/capture.png"
printf '[animation]\nenabled = false\n' >> "$ANDROMEDA_CONFIG"
"$ANDROMEDA" msg config-reload > /dev/null
for title in live idle; do
  mkfifo "$ANDROMEDA_RUNTIME_DIR/$title.control"
  FILL_COLOR=0xFF00FF00 REPAINT_ON_STDIN=1 FOLLOW_CONFIGURES=1 "$ANDROMEDA_UNMAP_CLIENT" "$title" 400 300 \
    <> "$ANDROMEDA_RUNTIME_DIR/$title.control" > "$ANDROMEDA_RUNTIME_DIR/$title.log" 2>&1 &
  await_events "$ANDROMEDA_RUNTIME_DIR/$title.log" mapped 1
done
"$ANDROMEDA" settle
id() { "$ANDROMEDA" windows --json | jq -r --arg t "$1" '.[] | select(.title == $t) | .id'; }
live=$(id live)
idle=$(id idle)
grim -T "$idle" "$IMAGE"
"$ANDROMEDA_CAPTURE_CLIENT" --window "$live" > "$LOG" 2>&1 &
await_lines "$LOG" 'frame .*' 1

mark=$(($(wc -l < "$ANDROMEDA_LOG") + 1))
"$ANDROMEDA" renderer-recover > /dev/null
await_log_since "$mark" "renderer recreated"
frames=$(grep -c 'frame .*' "$LOG")
printf G > "$ANDROMEDA_RUNTIME_DIR/live.control"
await_lines "$LOG" 'frame .*' $((frames + 1))
rm "$IMAGE"
printf G > "$ANDROMEDA_RUNTIME_DIR/idle.control"
sleep 0.3 # real time: the client commits on its next frame callback
"$ANDROMEDA" settle
grim -T "$idle" "$IMAGE"
green=$("$ANDROMEDA_PIXEL_PROBE" "$IMAGE" count 'g > 0.9 && r < 0.1 && b < 0.1')
((green > 100000)) || { echo "the capture after recovery shows $green green pixels"; exit 1; }
"$ANDROMEDA" windows > /dev/null
