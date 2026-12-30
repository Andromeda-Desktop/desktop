#!/usr/bin/env bash
# The pointer stays on screen when a lost GPU context is replaced: the old renderer frees the pointer's picture, and
# nothing else sets one until the pointer changes its shape.
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"

"$ANDROMEDA_POINTER_CLIENT" 1280 720 move 300 300 > /dev/null
"$ANDROMEDA" settle > /dev/null
shown() { "$ANDROMEDA" cursor-state --json | jq -e '(.ok // .).image != null' > /dev/null; }
shown || { echo "setup: no pointer before the recovery"; exit 1; }
mark=$(wc -l < "$ANDROMEDA_LOG")
"$ANDROMEDA" renderer-recover > /dev/null
await_log_since "$mark" "renderer recreated"
"$ANDROMEDA" settle > /dev/null
shown || { echo "the pointer is gone after the recovery"; exit 1; }
echo "the pointer keeps its picture through a new renderer"
