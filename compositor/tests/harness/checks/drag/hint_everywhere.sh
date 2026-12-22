#!/usr/bin/env bash
# Scrolling layout: a dragged tile shows where it lands at every point of the width, the bands beside both screen
# edges included.
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"

cat >> "$ANDROMEDA_CONFIG" <<'CONFIG'
[animation]
enabled = false
[colors]
insert_hint = "#FF0000FF"
[appearance]
drag_opacity = 0.0
[input.focus]
follows_mouse = false
[layout]
mode = "scrolling"
[layout.scrolling]
default_extent_fraction = 1.0
CONFIG
"$ANDROMEDA" msg config-reload > /dev/null
readonly SHOT="$ANDROMEDA_RUNTIME_DIR/shot.png"
for title in one two; do
  FILL_COLOR=0xFF0000FF FOLLOW_CONFIGURES=1 "$ANDROMEDA_UNMAP_CLIENT" "$title" 400 300 > "$ANDROMEDA_RUNTIME_DIR/$title.log" 2>&1 &
  await_events "$ANDROMEDA_RUNTIME_DIR/$title.log" mapped 1
done
"$ANDROMEDA" settle

for x in 2 60 200 640 1080 1220 1277; do
  pointer_hold 1280 720 move 640 300 mod logo press 272 move 660 300 move 680 300 move "$x" 360 \
    -- move 640 360 release 272 mod none
  "$ANDROMEDA" settle
  grim "$SHOT"
  read -r _ _ width _ < <("$ANDROMEDA_PIXEL_PROBE" "$SHOT" bbox 'r > 0.3 && g < 0.2 && b < 0.9')
  pointer_release
  "$ANDROMEDA" settle
  if ((width < 200)); then
    echo "with the pointer at x=$x the drop hint is $width px wide"
    exit 1
  fi
done
