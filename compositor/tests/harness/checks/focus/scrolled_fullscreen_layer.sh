#!/usr/bin/env bash
# A fullscreen column scrolled out of view no longer keeps a visible top-layer panel from the keyboard.
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"

printf '[layout.scrolling]\ndefault_extent_fraction = 1.0\n[animation]\nenabled = false\n' >> "$ANDROMEDA_CONFIG"
"$ANDROMEDA" msg config-reload > /dev/null
"$ANDROMEDA_UNMAP_CLIENT" game 400 300 > "$ANDROMEDA_RUNTIME_DIR/game.log" 2>&1 &
await_events "$ANDROMEDA_RUNTIME_DIR/game.log" mapped 1
"$ANDROMEDA" msg window-toggle-fullscreen > /dev/null
"$ANDROMEDA" settle
"$ANDROMEDA_UNMAP_CLIENT" editor 400 300 > "$ANDROMEDA_RUNTIME_DIR/editor.log" 2>&1 &
await_events "$ANDROMEDA_RUNTIME_DIR/editor.log" mapped 1
"$ANDROMEDA" settle
"$ANDROMEDA" windows --json | jq -e '.[] | select(.title == "game") | .fullscreen and .x <= -1280' > /dev/null \
  || { echo "setup: the fullscreen column is still on screen"; exit 1; }

"$ANDROMEDA_LAYER_CLIENT" HEADLESS-1 40 keyboard=exclusive > "$ANDROMEDA_RUNTIME_DIR/panel.log" 2>&1 &
await_events "$ANDROMEDA_RUNTIME_DIR/panel.log" keyboard-enter 1 "the launcher"
