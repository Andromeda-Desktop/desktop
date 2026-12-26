#!/usr/bin/env bash
# A tile dragged over a panel keeps its last drop target. A keybind that moves the window to another workspace empties
# the one it came from, which goes away, and the release over the panel leaves the window where the keybind put it.
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"

readonly BTN_LEFT=272
printf '[layout]\nmode = "scrolling"\n[layout.scrolling]\ndefault_extent_fraction = 0.5\n[animation]\nenabled = false\n' \
  >> "$ANDROMEDA_CONFIG"
"$ANDROMEDA" msg config-reload > /dev/null
"$ANDROMEDA_LAYER_CLIENT" HEADLESS-1 40 > "$ANDROMEDA_RUNTIME_DIR/panel.log" 2>&1 &
await_until 200 0.025 bash -c '"$ANDROMEDA" layers --json | jq -e "length > 0" > /dev/null' \
  || { echo "the panel never mapped"; exit 1; }

place() { "$ANDROMEDA" windows --json | jq -r --arg t "$1" '.[] | select(.title == $t) | "\(.workspace) \(.column)"'; }

"$ANDROMEDA_UNMAP_CLIENT" moves 400 300 > "$ANDROMEDA_RUNTIME_DIR/moves.log" 2>&1 &
await_window moves
"$ANDROMEDA" settle
"$ANDROMEDA" msg workspace-switch:2 > /dev/null
"$ANDROMEDA_UNMAP_CLIENT" stays 400 300 > "$ANDROMEDA_RUNTIME_DIR/stays.log" 2>&1 &
await_window stays
"$ANDROMEDA" settle
"$ANDROMEDA" msg workspace-switch:1 > /dev/null
"$ANDROMEDA" settle
[[ $("$ANDROMEDA" workspaces --json | jq length) == 3 ]] || { echo "setup: $("$ANDROMEDA" workspaces --json)"; exit 1; }

read -r x y < <("$ANDROMEDA" windows --json | jq -r '.[] | select(.title == "moves") | "\(.x + .w / 2 | round) \(.y + .h / 2 | round)"')
pointer_hold 1280 720 move "$x" "$y" mod logo press "$BTN_LEFT" move $((x + 60)) $((y + 40)) move 640 200 move 640 20 \
  -- release "$BTN_LEFT" mod none
[[ $(place moves) == *" -1" ]] || { echo "the drag did not lift the tile: $(place moves)"; exit 1; }
"$ANDROMEDA" msg window-move-to-workspace:2 > /dev/null
[[ $("$ANDROMEDA" workspaces --json | jq length) == 2 ]] || { echo "the emptied workspace is still there"; exit 1; }
moved=$(place moves)
pointer_release
"$ANDROMEDA" settle
[[ $(place moves) == "$moved" && $(place moves) != *" -1" ]] \
  || { echo "the release over the panel moved the window: $moved -> $(place moves)"; exit 1; }
echo "a drop over a panel after the workspace went away leaves the window where it is"
