#!/usr/bin/env bash
# Mod+right on a tile, then a keybind that moves the window to another workspace with the button still down: the
# workspace it leaves is empty and goes away, so the resize ends there. The release changes nothing in either place.
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"

readonly BTN_RIGHT=273
printf '[layout]\nmode = "scrolling"\n[layout.scrolling]\ndefault_extent_fraction = 0.5\n[animation]\nenabled = false\n' \
  >> "$ANDROMEDA_CONFIG"
"$ANDROMEDA" msg config-reload > /dev/null

box() { "$ANDROMEDA" windows --json | jq -r --arg t "$1" '.[] | select(.title == $t) | "\(.workspace) \(.x) \(.y) \(.w) \(.h)"'; }

# The tile on the second workspace keeps the first from being the last, which stays when it empties, and shows that the
# release leaves a neighbour alone.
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

read -r _ x y w h < <(box moves)
px=$((x + w - 20)) py=$((y + h / 2))
pointer_hold 1280 720 move "$px" "$py" mod logo press "$BTN_RIGHT" move $((px + 20)) "$py" move $((px + 40)) "$py" \
  -- mark released release "$BTN_RIGHT" mod none
"$ANDROMEDA" msg window-move-to-workspace:2 > /dev/null
[[ $("$ANDROMEDA" workspaces --json | jq length) == 2 ]] || { echo "the emptied workspace is still there"; exit 1; }
moved=$(box moves)
stays=$(box stays)
pointer_release
"$ANDROMEDA" settle
[[ $(box moves) == "$moved" && $(box stays) == "$stays" ]] \
  || { echo "the release resized a tile: $moved -> $(box moves), $stays -> $(box stays)"; exit 1; }

# The pointer is free again: a plain motion resizes nothing.
"$ANDROMEDA_POINTER_CLIENT" 1280 720 move 700 300 move 500 300
"$ANDROMEDA" settle
[[ $(box moves) == "$moved" ]] || { echo "the resize outlived its button: $moved -> $(box moves)"; exit 1; }
echo "a tile that changes workspace during a resize ends the resize"
