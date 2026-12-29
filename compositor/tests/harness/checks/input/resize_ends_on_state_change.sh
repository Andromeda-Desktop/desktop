#!/usr/bin/env bash
# A floating window that is tiled, maximized or made fullscreen while Mod+right still resizes it stops following the
# pointer: motion and release after the change leave it in its new place.
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"

readonly BTN_RIGHT=273
printf '[layout]\nmode = "scrolling"\n[layout.scrolling]\ndefault_extent_fraction = 0.5\n[animation]\nenabled = false\n' \
  >> "$ANDROMEDA_CONFIG"
"$ANDROMEDA" msg config-reload > /dev/null

box() { "$ANDROMEDA" windows --json | jq -r '.[0] | "\(.x) \(.y) \(.w) \(.h)"'; }
await_box() { await_until 100 0.05 box_is "$1"; }
box_is() { [[ $(box) == "$1" ]]; }
box_left() { ! box_is "$1"; }

FOLLOW_CONFIGURES=1 "$ANDROMEDA_UNMAP_CLIENT" resized 400 300 > "$ANDROMEDA_RUNTIME_DIR/resized.log" 2>&1 &
await_window resized
failed=0
for action in window-toggle-floating window-toggle-maximize window-toggle-maximize-to-edges window-toggle-fullscreen; do
  # Where the action puts the window when no resize runs.
  "$ANDROMEDA" msg window-toggle-floating > /dev/null
  "$ANDROMEDA" settle
  "$ANDROMEDA" msg "$action" > /dev/null
  "$ANDROMEDA" settle
  expected=$(box)
  "$ANDROMEDA" msg "$action" > /dev/null
  "$ANDROMEDA" settle

  read -r x y w h < <(box)
  px=$((x + w - 30)) py=$((y + h - 30))
  pointer_hold 1280 720 move "$px" "$py" mod logo press "$BTN_RIGHT" move $((px - 20)) $((py - 20)) \
    move $((px - 60)) $((py - 40)) -- move $((px - 90)) $((py - 60)) move $((px - 120)) $((py - 80)) \
    release "$BTN_RIGHT" mod none
  # The box follows once the client drew the new size.
  await_until 100 0.05 box_left "$x $y $w $h" || { echo "$action: the resize never began"; exit 1; }
  "$ANDROMEDA" msg "$action" > /dev/null
  pointer_release
  "$ANDROMEDA" settle
  await_box "$expected" || { echo "$action during a resize: $(box), want $expected"; failed=1; }

  # Back to a tile for the next round.
  [[ $action == window-toggle-floating ]] || "$ANDROMEDA" msg "$action" > /dev/null
  "$ANDROMEDA" settle
  [[ $("$ANDROMEDA" windows --json | jq -r '.[0].floating') == false ]] || "$ANDROMEDA" msg window-toggle-floating > /dev/null
  "$ANDROMEDA" settle
done
((failed == 0)) || exit 1
echo "a floating window that changes state during a resize keeps its new place"
