#!/usr/bin/env bash
# Spaces overview, scrolling workspace: a window dropped on the outer side of the first or last window opens a column
# beside it, and a drag that stops before the other cards close up still aims at what is under the pointer.
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"

cat >> "$ANDROMEDA_CONFIG" <<'CONFIG'
[animation]
enabled = false
[input.focus]
follows_mouse = false
[layout]
mode = "scrolling"
[layout.scrolling]
default_extent_fraction = 0.5
[overview]
style = "spaces"
CONFIG
"$ANDROMEDA" msg config-reload > /dev/null
readonly SHOT="$ANDROMEDA_RUNTIME_DIR/shot.png"
open() {
  FILL_COLOR=$2 FOLLOW_CONFIGURES=1 "$ANDROMEDA_UNMAP_CLIENT" "$1" 400 300 > "$ANDROMEDA_RUNTIME_DIR/$1.log" 2>&1 &
  await_events "$ANDROMEDA_RUNTIME_DIR/$1.log" mapped 1
}
# The middle of a window's card; the thumbs end above y 150.
middle() {
  local x y w h
  magick "$SHOT" -fill black -draw 'rectangle 0,0 1279,170' "$SHOT.main.png"
  read -r x y w h < <("$ANDROMEDA_PIXEL_PROBE" "$SHOT.main.png" bbox "$1")
  ((w > 0)) || { echo "no card for $1" >&2; return 1; }
  echo "$x $((y + h / 2)) $w"
}
drop() {
  local source=$1 target=$2 share=$3 expected=$4 sx sy sw tx ty tw order
  "$ANDROMEDA" msg overview-open > /dev/null
  "$ANDROMEDA" settle
  grim "$SHOT"
  read -r sx sy sw < <(middle "$source")
  # Lifted to an empty place first, so the target is measured after the other cards have closed up.
  pointer_hold 1280 720 move $((sx + sw / 2)) "$sy" press 272 move $((sx + sw / 2)) $((sy + 40)) move 100 600 \
    -- release 272
  "$ANDROMEDA" settle
  grim "$SHOT"
  read -r tx ty tw < <(middle "$target")
  "$ANDROMEDA_POINTER_CLIENT" 1280 720 move $((tx + tw * share / 100)) "$ty"
  "$ANDROMEDA" settle
  pointer_release
  "$ANDROMEDA" settle
  "$ANDROMEDA" msg overview-close > /dev/null
  "$ANDROMEDA" settle
  order=$("$ANDROMEDA" windows --json | jq -r 'sort_by(.x, .y) | map("\(.title):\(.h)") | join(" ")')
  if [[ $order != "$expected" ]]; then
    echo "dropped at $share % of the card, the row reads '$order' instead of '$expected'"
    exit 1
  fi
}

open blue 0xFF0000FF
open green 0xFF00FF00
"$ANDROMEDA" settle
full=$("$ANDROMEDA" windows --json | jq -r '.[0].h')
readonly BLUE='b > 0.4 && r < 0.2 && g < 0.2' GREEN='g > 0.4 && r < 0.2 && b < 0.2'
drop "$GREEN" "$BLUE" 15 "green:$full blue:$full"
drop "$GREEN" "$BLUE" 85 "blue:$full green:$full"
