#!/usr/bin/env bash
# Scrolling layout: the only window of a workspace shows the place it takes when it is dropped, wherever it is dragged,
# in a centered and in a flush row and with a width of its own.
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"

readonly SHOT="$ANDROMEDA_RUNTIME_DIR/shot.png"
write_config() {
  cat >> "$ANDROMEDA_CONFIG" <<CONFIG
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
default_extent_fraction = 0.4
center_underfull_strip = $1
CONFIG
}
cp "$ANDROMEDA_CONFIG" "$ANDROMEDA_RUNTIME_DIR/base.toml"

check() {
  local label=$1 x before after hint_x hint_w
  read -r before < <("$ANDROMEDA" windows --json | jq -r '.[0] | "\(.x) \(.w)"')
  for x in 2 640 1277; do
    pointer_hold 1280 720 move 640 300 mod logo press 272 move 660 300 move 680 300 move "$x" 360 \
      -- move 640 360 release 272 mod none
    "$ANDROMEDA" settle
    grim "$SHOT"
    read -r hint_x _ hint_w _ < <("$ANDROMEDA_PIXEL_PROBE" "$SHOT" bbox 'r > 0.3 && g < 0.2 && b < 0.9')
    pointer_release
    "$ANDROMEDA" settle
    read -r after < <("$ANDROMEDA" windows --json | jq -r '.[0] | "\(.x) \(.w)"')
    if [[ $after != "$before" ]]; then
      echo "$label, x=$x: the window moved from $before to $after"
      exit 1
    fi
    if ((hint_x < ${after% *} - 2 || hint_x > ${after% *} + 2 || hint_w < ${after#* } - 4 || hint_w > ${after#* } + 4)); then
      echo "$label, x=$x: the hint is at $hint_x, $hint_w wide; the window landed at $after"
      exit 1
    fi
  done
}

FILL_COLOR=0xFF00FF00 FOLLOW_CONFIGURES=1 "$ANDROMEDA_UNMAP_CLIENT" one 400 300 > "$ANDROMEDA_RUNTIME_DIR/one.log" 2>&1 &
await_events "$ANDROMEDA_RUNTIME_DIR/one.log" mapped 1
for centered in true false; do
  cp "$ANDROMEDA_RUNTIME_DIR/base.toml" "$ANDROMEDA_CONFIG"
  write_config "$centered"
  "$ANDROMEDA" msg config-reload > /dev/null
  "$ANDROMEDA" settle
  check "centered=$centered"
  "$ANDROMEDA" msg window-set-primary-extent:0.63 > /dev/null
  "$ANDROMEDA" settle
  check "centered=$centered, own width"
done
