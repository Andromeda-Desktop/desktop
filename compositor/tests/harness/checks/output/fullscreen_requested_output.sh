#!/usr/bin/env bash
# harness: outputs=2
# A client that names a monitor for fullscreen gets that monitor, both as it opens and later.
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"

readonly CONTROL="$ANDROMEDA_RUNTIME_DIR/control"
mkfifo "$CONTROL"
left() { "$ANDROMEDA" outputs | awk -v n="$1" '$1 == n {f = 1; next} f && /Position:/ {split($2, p, ","); print p[1]; exit}'; }
"$ANDROMEDA_POINTER_CLIENT" 2560 720 move $(($(left HEADLESS-1) + 640)) 360 mod none
state() { "$ANDROMEDA" windows --json | jq -r --arg t "$1" '.[] | select(.title == $t) | "\(.fullscreen) \(.output)"'; }

FULLSCREEN_OUTPUT=HEADLESS-2 OPEN_FULLSCREEN=1 "$ANDROMEDA_UNMAP_CLIENT" opening 400 300 > "$ANDROMEDA_RUNTIME_DIR/opening.log" 2>&1 &
opening=$!
await_events "$ANDROMEDA_RUNTIME_DIR/opening.log" mapped 1
"$ANDROMEDA" settle
[[ $(state opening) == "true HEADLESS-2" ]] || { echo "opened on the wrong monitor: $(state opening)"; exit 1; }
kill "$opening"

FULLSCREEN_OUTPUT=HEADLESS-2 FULLSCREEN_ON_STDIN=1 "$ANDROMEDA_UNMAP_CLIENT" later 400 300 <> "$CONTROL" > "$ANDROMEDA_RUNTIME_DIR/later.log" 2>&1 &
await_events "$ANDROMEDA_RUNTIME_DIR/later.log" mapped 1
"$ANDROMEDA" settle
[[ $(state later) == "false HEADLESS-1" ]] || { echo "setup: $(state later)"; exit 1; }
printf f > "$CONTROL"
await_events "$ANDROMEDA_RUNTIME_DIR/later.log" fullscreen-requested 1
"$ANDROMEDA" settle
[[ $(state later) == "true HEADLESS-2" ]] || { echo "went fullscreen on the wrong monitor: $(state later)"; exit 1; }
