#!/usr/bin/env bash
# Spaces: during a slow swipe into the overview, no workspace thumbnail shows while the moving workspace frame still
# overlaps the thumbnail strip; the fingers, not the appear spring, decide when the strip is clear.
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"

readonly RED='r > 0.6 && g < 0.15 && b < 0.15'
readonly BLUE='b > 0.45 && r < 0.25 && g < 0.25'
IMAGE="$ANDROMEDA_RUNTIME_DIR/swipe.png"

cat >> "$ANDROMEDA_CONFIG" <<'CONFIG'
[overview]
style = "spaces"
background_blur = false
CONFIG
"$ANDROMEDA" msg config-reload > /dev/null

wait_title() {
  for _ in $(seq 80); do
    [[ -n $("$ANDROMEDA" windows --json | jq -r --arg t "$1" '.[] | select(.title == $t) | .id') ]] && return 0
    sleep 0.025
  done
  echo "$1 never mapped"
  exit 1
}

FILL_COLOR=0xFFFF0000 "$ANDROMEDA_UNMAP_CLIENT" red 1200 700 > /dev/null 2>&1 &
wait_title red
"$ANDROMEDA" msg workspace-switch:2 > /dev/null
FILL_COLOR=0xFF0000FF "$ANDROMEDA_UNMAP_CLIENT" blue 1200 700 > /dev/null 2>&1 &
wait_title blue
"$ANDROMEDA" msg workspace-switch:1 > /dev/null
"$ANDROMEDA" settle > /dev/null

# The settled overview: desktop 2's blue thumb marks the strip.
"$ANDROMEDA" msg overview-open > /dev/null
"$ANDROMEDA" settle > /dev/null
grim -l 0 -o HEADLESS-1 "$IMAGE"
read -r _ ty _ th < <("$ANDROMEDA_PIXEL_PROBE" "$IMAGE" bbox "$BLUE")
((th > 0)) || { echo "no blue thumb in the settled overview"; exit 1; }
strip_bottom=$((ty + th))
"$ANDROMEDA" msg overview-close > /dev/null
"$ANDROMEDA" settle > /dev/null

"$ANDROMEDA" clock-freeze > /dev/null
"$ANDROMEDA" swipe-test begin 1000 4 --json > /dev/null
bad=0 log=()
for i in $(seq 40); do
  "$ANDROMEDA" swipe-test update $((1000 + 16 * i)) 0 -4 --json > /dev/null
  "$ANDROMEDA" clock-advance 16 > /dev/null
  ((i % 2 == 0)) || continue
  grim -l 0 -o HEADLESS-1 "$IMAGE"
  # The thumbs sit near the middle of the strip; red at its left end is the moving frame.
  read -r frame < <("$ANDROMEDA_PIXEL_PROBE" "$IMAGE" count "$RED" "300x${strip_bottom}+0+0")
  read -r thumb < <("$ANDROMEDA_PIXEL_PROBE" "$IMAGE" count "$BLUE" "1280x${strip_bottom}+0+0")
  log+=("$i:$frame/$thumb")
  ((frame > 40 && thumb > 40)) && bad=$((bad + 1))
done
"$ANDROMEDA" clock-resume > /dev/null
((bad == 0)) || {
  echo "$bad frames show a thumb while the frame overlaps the strip (step:frame px/thumb px ${log[*]})"
  exit 1
}
echo "no thumb under the moving frame (step:frame px/thumb px ${log[*]})"
