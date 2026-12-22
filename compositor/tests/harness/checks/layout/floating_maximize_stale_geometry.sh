#!/usr/bin/env bash
# Electron can draw at the maximized size and still declare its old window geometry. A maximized float shows all of what
# the client drew, not the part inside that stale geometry, which left its content cut off at the old width.
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"

cat >> "$ANDROMEDA_CONFIG" <<'CONFIG'

[animation]
enabled = false

[appearance]
border_width = 0
outer_border_width = 0
corner_radius = 0

[layout.scrolling]
default_extent_fraction = 0.5
CONFIG
"$ANDROMEDA" msg config-reload > /dev/null

readonly LOG="$ANDROMEDA_RUNTIME_DIR/stale-float.log"
STALE_GEOMETRY=1 "$ANDROMEDA_SUBSURFACE_CLIENT" stale-float 600 400 > "$LOG" 2>&1 &
await_lines "$LOG" mapped 1
"$ANDROMEDA" msg window-toggle-floating > /dev/null
await_field stale-float floating true
"$ANDROMEDA" settle > /dev/null

blue_width() {
  grim "$ANDROMEDA_RUNTIME_DIR/stale-float.png"
  local w
  read -r _ _ w _ < <("$ANDROMEDA_PIXEL_PROBE" "$ANDROMEDA_RUNTIME_DIR/stale-float.png" bbox 'b > 0.5 && r < 0.3 && g < 0.3')
  echo "$w"
}

before=$(blue_width)
"$ANDROMEDA" msg window-toggle-maximize > /dev/null
await_field stale-float maximized true
"$ANDROMEDA" settle > /dev/null
shown=0
for _ in $(seq 40); do
  shown=$(blue_width)
  ((shown >= 1200)) && break
  sleep 0.05
done
if ((shown < 1200)); then
  echo "the maximized float shows ${shown} px of its content (it was $before px wide before): $(tail -n 2 "$LOG" | tr '\n' ' ')"
  exit 1
fi
echo "the maximized float shows its whole content: $before -> $shown px"
