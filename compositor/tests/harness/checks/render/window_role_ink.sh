#!/usr/bin/env bash
# Bar glass inside an app window (a video player's controls) takes its ink from the window's own subsurface below it,
# tells the client, and draws inside the brightness range of that ink.
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"

readonly CLIENT="${ANDROMEDA_SUBSURFACE_CLIENT:-./build-debug/tests/subsurface-client}"

cat >> "$ANDROMEDA_CONFIG" <<'CONFIG'

[animation]
enabled = false
[appearance]
border_width = 0
outer_border_width = 0
corner_radius = 0
[appearance.blur]
enabled = true
CONFIG
"$ANDROMEDA" msg config-reload > /dev/null

# case <name> <video colour> <ink> <lowest> <highest brightness of the glass>
case_of() {
  local name=$1 color=$2 ink=$3 lo=$4 hi=$5
  local log="$ANDROMEDA_RUNTIME_DIR/$name.log" shot="$ANDROMEDA_RUNTIME_DIR/$name.png" x y value client
  CHILD_BELOW=1 CHILD_COLOR=$color DSK_SHAPE="100 100 200 48 0 0 0 0" DSK_ROLE=1 "$CLIENT" "$name" > "$log" 2>&1 &
  client=$!
  await_lines "$log" mapped 1
  await_lines "$log" "dsk-ink $ink" 1
  "$ANDROMEDA" settle
  read -r x y < <("$ANDROMEDA" windows --json | jq -r --arg t "$name" '.[] | select(.title == $t) | "\(.x) \(.y)"')
  grim "$shot"
  value=$("$ANDROMEDA_PIXEL_PROBE" "$shot" mean "100x16+$((x + 150))+$((y + 116))" | awk '{ print ($1 + $2 + $3) / 765 }')
  awk -v v="$value" -v lo="$lo" -v hi="$hi" 'BEGIN { exit !(v >= lo && v <= hi) }' || {
    echo "$name: the glass draws $value, want $lo to $hi"
    exit 1
  }
  echo "$name: $ink ink on $value"
  kill "$client"
  wait "$client" 2> /dev/null || true
}
case_of bright-video 0xFFFFFFFF black 0.6 0.97
case_of dark-video 0xFF101010 white 0.06 0.35

# A cut to one bright frame that then stands still, as a paused video: the held flip completes with no new frame.
readonly LOG="$ANDROMEDA_RUNTIME_DIR/paused-video.log" FIFO="$ANDROMEDA_RUNTIME_DIR/paused-video.fifo"
mkfifo "$FIFO"
exec {commands}<> "$FIFO"
CHILD_ON_STDIN=1 CHILD_BELOW=1 CHILD_COLOR=0xFF101010 DSK_SHAPE="100 100 200 48 0 0 0 0" DSK_ROLE=1 \
  "$CLIENT" paused-video <&"$commands" > "$LOG" 2>&1 &
client=$!
trap 'kill "$client" 2> /dev/null || true' EXIT
await_lines "$LOG" mapped 1
await_lines "$LOG" "dsk-ink white" 1
printf w >&"$commands"
await_lines "$LOG" child-white 1
await_lines "$LOG" "dsk-ink black" 1
echo "paused-video: black ink after one bright frame"
