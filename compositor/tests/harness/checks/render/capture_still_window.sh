#!/usr/bin/env bash
# A window's picture in a still is the window as a person calls it: the server title bar and the content under it, whole
# although another window covers it, opaque although it is dimmed on screen, its glass title bar solid, no border.
set -euo pipefail
source "$(dirname "$ANDROMEDA_HARNESS_LIB")/title_bar.sh"
fail() { echo "$1"; exit 1; }

readonly DIR="$ANDROMEDA_RUNTIME_DIR/still-window"
readonly LOG="$DIR/still.log"
mkdir -p "$DIR"
pids=()
trap 'kill "${pids[@]}" 2> /dev/null || true' EXIT

cat >> "$ANDROMEDA_CONFIG" << 'CONFIG'

[animation]
enabled = false
[appearance]
ui_scale = 1.0
border_width = 2
outer_border_width = 0
corner_radius = 16
[appearance.shadow]
enabled = false
[appearance.blur]
enabled = true
[appearance.title_bar]
mode = "forced"
height = 28
[colors.title_bar]
background = "#00FFFF80"
background_unfocused = "#FF00FF80"
[output.HEADLESS-1]
scale = 1.5
[[window_rule]]
match.title = "^still-(under|cover)$"
blur = true
default_floating = true
default_floating_size_px = { width = 480, height = 300 }
default_position = { x = 100, y = 128, anchor = "top_left" }
[[window_rule]]
match.title = "^still-under$"
opacity = 0.5
CONFIG
"$ANDROMEDA" msg config-reload > /dev/null
"$ANDROMEDA" settle > /dev/null

APP_ID=still-under FILL_COLOR=0xFF0000FF "$ANDROMEDA_UNMAP_CLIENT" still-under 480 300 > "$DIR/under.log" 2>&1 &
pids+=($!)
await_lines "$DIR/under.log" mapped 1
title_bar_wait_box still-under 480x300+100+128
APP_ID=still-cover FILL_COLOR=0xFF00FF00 "$ANDROMEDA_UNMAP_CLIENT" still-cover 480 300 > "$DIR/cover.log" 2>&1 &
pids+=($!)
await_lines "$DIR/cover.log" mapped 1
title_bar_wait_box still-cover 480x300+100+128
"$ANDROMEDA" settle > /dev/null

mkfifo "$DIR/control"
exec {control}<> "$DIR/control"
STILL_DIR="$DIR" "$ANDROMEDA_STILL_CLIENT" <&"$control" > "$LOG" 2>&1 &
pids+=($!)
await_lines "$LOG" 'ready' 1
printf 'still\n' >&"$control"
await_lines "$LOG" 'still 1 done' 1
grep -q 'save-failed' "$LOG" && fail "a buffer could not be imported: $(grep save-failed "$LOG")"

# The box starts at the title bar, 28 above the content, and the radius is the one inside the 2 px border.
line=$(grep '^still 1 window still-under ' "$LOG") || fail "no window event for the covered window: $(cat "$LOG")"
[[ $line == *' box 100 100 480 328 radius 14 '* && $line == *' buffer 720x492 '* ]] \
  || fail "the covered window's box, radius or buffer: $line"

picture="$DIR/window-still-under.png"
count() { "$ANDROMEDA_PIXEL_PROBE" "$picture" count "$@"; }
# The bar is the 42 buffer rows on top: its unfocused colour although glass and dimmed on screen, under its title and buttons.
magick "$picture" -crop 720x42+0+0 +repage "$DIR/bar.png"
read -r magenta < <("$ANDROMEDA_PIXEL_PROBE" "$DIR/bar.png" count 'r > 0.9 && g < 0.1 && b > 0.9')
((magenta > 720 * 42 * 3 / 4)) || fail "the title bar holds $magenta of $((720 * 42)) pixels of its colour"
# Opaque everywhere but in the rounded corners: the bar past them, and all of the content.
for region in 660x42+30+0 720x450+0+42; do
  least=$(magick "$picture" -alpha extract -crop "$region" +repage -format '%[fx:minima]' info:)
  [[ $least == 1 ]] || fail "the picture is transparent (alpha $least) in $region"
done
corner=$(magick "$picture" -alpha extract -crop 1x1+0+0 +repage -format '%[fx:minima]' info:)
[[ $corner == 0 ]] || fail "the title bar corner is not rounded: alpha $corner"
read -r blue green < <(count 'b > 0.9 && r < 0.1 && g < 0.1' 'g > 0.9 && r < 0.1 && b < 0.1')
((blue == 720 * 450 && green == 0)) || fail "the content holds $blue blue and $green pixels of the covering window"
echo "the covered window's picture holds its title bar and content, whole and opaque"
