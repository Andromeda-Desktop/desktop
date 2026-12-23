#!/usr/bin/env bash
# A float whose client redraws at every size but keeps declaring its first window geometry (Electron) keeps the size a
# pointer resize gave it, instead of jumping back to the stale one on release.
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"

cat >> "$ANDROMEDA_CONFIG" <<'CONFIG'

[animation]
enabled = false

[layout.scrolling]
default_extent_fraction = 0.5
CONFIG
"$ANDROMEDA" msg config-reload > /dev/null

STALE_GEOMETRY=1 "$ANDROMEDA_SUBSURFACE_CLIENT" stale-resize 600 400 > "$ANDROMEDA_RUNTIME_DIR/stale.log" 2>&1 &
await_lines "$ANDROMEDA_RUNTIME_DIR/stale.log" mapped 1
"$ANDROMEDA" msg window-toggle-floating > /dev/null
await_field stale-resize floating true
"$ANDROMEDA" settle > /dev/null

read -r x y w h < <(window_by_title stale-resize | jq -r '"\(.x) \(.y) \(.w) \(.h)"')
"$ANDROMEDA_POINTER_CLIENT" 1280 720 move $((x + w - 20)) $((y + h / 2)) mod logo press 273 \
  move $((x + w + 40)) $((y + h / 2)) pause 100 move $((x + w + 130)) $((y + h / 2)) pause 100 release 273 mod none
"$ANDROMEDA" settle > /dev/null
await_field stale-resize w $((w + 150))
await_field stale-resize x "$x"

# Smaller than the declared geometry too, and with no request in between: tile it, let it redraw, float it again.
read -r x y w h < <(window_by_title stale-resize | jq -r '"\(.x) \(.y) \(.w) \(.h)"')
"$ANDROMEDA_POINTER_CLIENT" 1280 720 move $((x + w - 20)) $((y + h / 2)) mod logo press 273 \
  move $((x + w - 120)) $((y + h / 2)) pause 100 move $((x + w - 320)) $((y + h / 2)) pause 100 release 273 mod none
"$ANDROMEDA" settle > /dev/null
await_field stale-resize w $((w - 300))
"$ANDROMEDA" msg window-toggle-floating > /dev/null
await_field stale-resize floating false
"$ANDROMEDA" settle > /dev/null
"$ANDROMEDA" msg window-toggle-floating > /dev/null
await_field stale-resize floating true
"$ANDROMEDA" settle > /dev/null
await_field stale-resize w $((w - 300))
echo "the float kept its dragged widths: $((w - 150)) -> $w -> $((w - 300))"
