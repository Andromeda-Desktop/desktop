#!/usr/bin/env bash
# Glass of the overlay over a still blurs the held picture: the window that stood there, not the wallpaper and not what
# the screen would show now.
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"
fail() { echo "$1"; exit 1; }

readonly DIR="$ANDROMEDA_RUNTIME_DIR/still-glass"
readonly LOG="$DIR/still.log"
mkdir -p "$DIR"
pids=()
trap 'kill "${pids[@]}" 2> /dev/null || true' EXIT

cat >> "$ANDROMEDA_CONFIG" << 'CONFIG'

[animation]
enabled = false
[appearance.blur]
enabled = true
[colors]
backdrop = "#FF0000FF"
[[window_rule]]
match.title = "^still-glass$"
default_floating = true
default_floating_size_px = { width = 120, height = 400 }
default_position = { x = 0, y = 0, anchor = "top_left" }
CONFIG
"$ANDROMEDA" msg config-reload > /dev/null
"$ANDROMEDA" settle > /dev/null

FILL_COLOR=0xFF0000FF "$ANDROMEDA_UNMAP_CLIENT" still-glass 120 400 > "$DIR/window.log" 2>&1 &
window=$!
pids+=("$window")
await_lines "$DIR/window.log" mapped 1
"$ANDROMEDA" settle > /dev/null

mkfifo "$DIR/control"
exec {control}<> "$DIR/control"
STILL_DIR="$DIR" "$ANDROMEDA_STILL_CLIENT" <&"$control" > "$LOG" 2>&1 &
pids+=($!)
await_lines "$LOG" 'ready' 1
say() { printf '%s\n' "$*" >&"$control"; }
say "still quiet"
say "overlay HEADLESS-1 20000000 240 160 blur"
await_lines "$LOG" 'still 1 done' 1
await_lines "$LOG" 'overlay-mapped HEADLESS-1' 1

# Live, only the wallpaper is left under the overlay; the held picture still has the window.
kill "$window"
wait "$window" 2> /dev/null || true
"$ANDROMEDA" settle > /dev/null

capture="$DIR/capture.log"
"$ANDROMEDA_CAPTURE_CLIENT" --output HEADLESS-1 --save "$DIR/screen.png" > "$capture" 2>&1 &
pids+=($!)
await_lines "$capture" 'saved HEADLESS-1 ' 1
# The held window covers the left half of the overlay, the wallpaper the right one. Away from the edge between them each
# keeps its colour; at the edge the glass mixes them.
count() {
  magick "$DIR/screen.png" -crop "$1" +repage "$DIR/part.png"
  "$ANDROMEDA_PIXEL_PROBE" "$DIR/part.png" count "$2"
}
held=$(count 40x80+20+60 'b > 0.5 && r < 0.3')
beside=$(count 40x80+190+60 'r > 0.5 && b < 0.3')
mixed=$(count 40x80+100+60 'r > 0.15 && b > 0.15')
((held == 40 * 80)) || fail "the glass over the held window shows $held of $((40 * 80)) pixels of its colour"
((beside == 40 * 80)) || fail "the glass over the wallpaper shows $beside of $((40 * 80)) pixels of its colour"
((mixed >= 4 * 80)) || fail "the glass does not blur what it holds: $mixed mixed pixels at the window's edge"
echo "the overlay's glass blurs the held picture"
