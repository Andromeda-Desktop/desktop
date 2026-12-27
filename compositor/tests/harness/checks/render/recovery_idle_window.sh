#!/usr/bin/env bash
# A lost GPU context is replaced while windows are up that have nothing to draw. The screen looks the same after it,
# with the window behind on another desktop too, and the outputs go quiet again.
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"

printf '[animation]\nenabled = false\n' >> "$ANDROMEDA_CONFIG"
"$ANDROMEDA" msg config-reload > /dev/null
FILL_COLOR=0xFFFF0000 "$ANDROMEDA_UNMAP_CLIENT" hidden 400 300 > "$ANDROMEDA_RUNTIME_DIR/hidden.log" 2>&1 &
await_window hidden
"$ANDROMEDA" settle
"$ANDROMEDA" msg workspace-switch:2 > /dev/null
FILL_COLOR=0xFF00FF00 "$ANDROMEDA_UNMAP_CLIENT" shown 400 300 > "$ANDROMEDA_RUNTIME_DIR/shown.log" 2>&1 &
await_window shown
"$ANDROMEDA_LAYER_CLIENT" HEADLESS-1 40 > "$ANDROMEDA_RUNTIME_DIR/panel.log" 2>&1 &
await_events "$ANDROMEDA_RUNTIME_DIR/panel.log" ready 1 "the panel"
"$ANDROMEDA" settle

readonly BEFORE="$ANDROMEDA_RUNTIME_DIR/before.png" AFTER="$ANDROMEDA_RUNTIME_DIR/after.png"
grim "$BEFORE"
count() { "$ANDROMEDA_PIXEL_PROBE" "$1" count "$2"; }
green=$(count "$BEFORE" 'g > 0.9 && r < 0.1 && b < 0.1')
((green > 100000)) || { echo "setup: $green green pixels"; exit 1; }

mark=$(wc -l < "$ANDROMEDA_LOG")
"$ANDROMEDA" renderer-recover > /dev/null
await_log_since "$mark" "renderer recreated"
"$ANDROMEDA" settle
commits() { "$ANDROMEDA" output-commits --json | jq -r '."HEADLESS-1" // .ok."HEADLESS-1"'; }
before=$(commits)
sleep 1 # real time: nothing may commit within the window
idle=$(($(commits) - before))
grim "$AFTER"
now=$(count "$AFTER" 'g > 0.9 && r < 0.1 && b < 0.1')
((now == green)) || { echo "the idle window shows $now green pixels after the recovery, $green before"; exit 1; }
different=$(compare -metric AE "$BEFORE" "$AFTER" null: 2>&1 | grep -oE '^[0-9]+' || true)
[[ $different == 0 ]] || { echo "$different pixels differ after the recovery"; exit 1; }
((idle <= 2)) || { echo "the output committed $idle times in a second with nothing to draw"; exit 1; }

"$ANDROMEDA" msg workspace-switch:1 > /dev/null
"$ANDROMEDA" settle
grim "$AFTER"
red=$(count "$AFTER" 'r > 0.9 && g < 0.1 && b < 0.1')
((red > 100000)) || { echo "the window of the other desktop shows $red red pixels after the recovery"; exit 1; }
echo "idle windows are still there after a renderer recovery"
