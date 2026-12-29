#!/usr/bin/env bash
# clock-advance answers with a frame that began after it: one the render thread already held shows the time before.
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"
commits() { "$ANDROMEDA" output-commits --json | jq -r '."HEADLESS-1" // .ok."HEADLESS-1"'; }

FILL_COLOR=0xFFFF0000 "$ANDROMEDA_UNMAP_CLIENT" first 600 500 > "$ANDROMEDA_RUNTIME_DIR/a.log" 2>&1 &
await_lines "$ANDROMEDA_RUNTIME_DIR/a.log" mapped 1
"$ANDROMEDA" settle
"$ANDROMEDA" clock-freeze
"$ANDROMEDA" msg workspace-switch:2 > /dev/null
"$ANDROMEDA" clock-advance 20

before=$(commits)
"$ANDROMEDA" stall-submit 800 > /dev/null
sleep 0.2 # real time: the render thread holds the frame
(($(commits) == before)) || { echo "the frame was not held: nothing is proven"; exit 1; }
# The slide between the workspaces moves on, so the frame after the held one is committed too. Held as well, it cannot
# be committed between an early answer and the count.
"$ANDROMEDA" stall-submit 800 > /dev/null
"$ANDROMEDA" clock-advance 50
after=$(commits)
((after >= before + 2)) || { echo "clock-advance answered with the held frame: $((after - before)) commits, want 2"; exit 1; }
"$ANDROMEDA" clock-resume
echo "clock-advance waits for a frame that began after it"
