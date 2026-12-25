#!/usr/bin/env bash
# harness: outputs=2
# dsk_still_v1: every screen holds one frame while a client on it goes on moving, the handed-out dmabufs are what the
# screens show, windows and the pointer come on their own, a secure window is in neither, and destroy shows the desktop.
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"
fail() { echo "$1"; exit 1; }

readonly DIR="$ANDROMEDA_RUNTIME_DIR/still"
readonly LOG="$DIR/still.log"
readonly GREEN='g > 0.9 && r < 0.1 && b < 0.1'
readonly BLACK='r < 0.05 && g < 0.05 && b < 0.05'
readonly BLUE='b > 0.9 && r < 0.1 && g < 0.1'
mkdir -p "$DIR"
pids=()
trap 'kill "${pids[@]}" 2> /dev/null || true' EXIT

cat >> "$ANDROMEDA_CONFIG" <<'CONFIG'

[animation]
enabled = false

[colors]
backdrop = "#804020FF"

[output.HEADLESS-2]
scale = 1.5
CONFIG
"$ANDROMEDA" msg config-reload > /dev/null
"$ANDROMEDA" settle > /dev/null

"$ANDROMEDA_SUBSURFACE_CLIENT" still-window > "$DIR/window.log" 2>&1 &
pids+=($!)
await_lines "$DIR/window.log" mapped 1
SECURE=child CHILD_COLOR=0xFF00FF00 "$ANDROMEDA_SUBSURFACE_CLIENT" still-secure > "$DIR/secure.log" 2>&1 &
pids+=($!)
await_lines "$DIR/secure.log" mapped 1

mkfifo "$DIR/control"
exec {control}<> "$DIR/control"
STILL_DIR="$DIR" "$ANDROMEDA_STILL_CLIENT" <&"$control" > "$LOG" 2>&1 &
pids+=($!)
await_lines "$LOG" 'ready' 1
say() { printf '%s\n' "$*" >&"$control"; }
say "animate HEADLESS-2"
await_lines "$LOG" 'animating' 1
# The layout is 2133 wide: HEADLESS-2 takes 853 logical pixels, then HEADLESS-1.
"$ANDROMEDA_POINTER_CLIENT" 2133 720 move 953 600 > /dev/null
"$ANDROMEDA" settle > /dev/null

# Writes what an output shows now to "$2", with the pointer's square on HEADLESS-1 painted over.
read_screen() {
  local log="$DIR/screen.log" capture
  : > "$log"
  "$ANDROMEDA_CAPTURE_CLIENT" --output "$1" --save "$DIR/raw.png" > "$log" 2>&1 &
  capture=$!
  await_lines "$log" "saved $1 " 1
  kill "$capture"
  wait "$capture" 2> /dev/null || true
  mask "$1" "$DIR/raw.png" "$2"
}
# The captures carry a software pointer, which the still does not. On HEADLESS-2 a capture also rounds the secure window
# at logical 205..845 out to whole logical pixels: one black column more on each side of its 307.5..1267.5.
mask() {
  if [[ $1 == HEADLESS-1 ]]; then
    magick "$2" -alpha off -fill black -draw 'rectangle 70,570 160,660' "$3"
  else
    magick "$2" -alpha off -fill black -draw 'rectangle 306,12 306,707' -draw 'rectangle 1268,12 1268,707' "$3"
  fi
}
differing() { { magick compare -metric AE "$1" "$2" null: 2>&1 || true; } | awk '{ print int($1) }'; }
frames() {
  local before
  before=$(grep -c '^frames ' "$LOG" || true)
  say frames
  await_lines "$LOG" 'frames ' $((before + 1)) > /dev/null
  grep '^frames ' "$LOG" | tail -1 | awk '{ print $2 }'
}
drew_at_least() { (($(frames) >= $1)); }

say "still pointer"
say "overlay HEADLESS-1"
await_lines "$LOG" 'still 1 done' 1
grep -q '^still 1 failed' "$LOG" && fail "the still failed: $(grep '^still 1 failed' "$LOG")"
grep -q 'save-failed' "$LOG" && fail "a buffer could not be imported: $(grep save-failed "$LOG")"
grep -q '^still 1 frame HEADLESS-1 1280x720 scale 120 transform 0 primaries 1 transfer 14 white 0' "$LOG" \
  || fail "frame of HEADLESS-1: $(grep ' frame ' "$LOG")"
grep -q '^still 1 frame HEADLESS-2 1280x720 scale 180 ' "$LOG" || fail "frame of HEADLESS-2: $(grep ' frame ' "$LOG")"
grep -q '^still 1 window still-window ' "$LOG" || fail "no window event for the plain window: $(grep ' window ' "$LOG")"
grep -q '^still 1 window still-secure ' "$LOG" && fail "a secure window came as a window"
grep -q '^still 1 pointer 953 600 ' "$LOG"|| fail "pointer: $(grep ' pointer ' "$LOG" || echo none)"

# Both windows are on HEADLESS-2: the secure one is black in the handed-out frame, and the plain one is there.
read -r green black blue < <("$ANDROMEDA_PIXEL_PROBE" "$DIR/frame-HEADLESS-2.png" count "$GREEN" "$BLACK" "$BLUE")
((green == 0 && black > 100000 && blue > 100000)) \
  || fail "the frame shows $green green, $black black and $blue blue pixels"
# The window's own picture is its whole content at the screen's scale, also the part off the screen.
read -r _ _ _ _ _ _ _ width height _ < <(grep '^still 1 window still-window ' "$LOG")
read -r window_blue < <("$ANDROMEDA_PIXEL_PROBE" "$DIR/window-still-window.png" count "$BLUE")
read -r across down < <(magick identify -format '%w %h\n' "$DIR/window-still-window.png")
((across == width * 3 / 2 && down == height * 3 / 2)) \
  || fail "the window picture is $across x $down, its box $width x $height at scale 1.5"
((window_blue > across * down * 9 / 10)) || fail "the window picture holds $window_blue blue of $across x $down pixels"

# Held: two reads 18 client frames apart are equal, and equal to the dmabufs.
for output in HEADLESS-1 HEADLESS-2; do
  mask "$output" "$DIR/frame-$output.png" "$DIR/handed-$output.png"
  read_screen "$output" "$DIR/first-$output.png"
done
drew=$(frames)
await_until 200 0.025 drew_at_least $((drew + 18)) || fail "the client below stopped drawing on a held screen: $(frames)"
for output in HEADLESS-1 HEADLESS-2; do
  read_screen "$output" "$DIR/second-$output.png"
  moved=$(differing "$DIR/first-$output.png" "$DIR/second-$output.png")
  ((moved == 0)) || fail "$output changed while held: $moved pixels"
  wrong=$(differing "$DIR/first-$output.png" "$DIR/handed-$output.png")
  ((wrong == 0)) || fail "$output does not show the handed-out buffer: $wrong pixels differ"
done

# The named overlay is drawn over the held picture.
say "overlay HEADLESS-1 FFFFFF00 64 64"
await_lines "$LOG" 'overlay-mapped HEADLESS-1' 2
read_screen HEADLESS-1 "$DIR/overlaid.png"
read -r yellow < <("$ANDROMEDA_PIXEL_PROBE" "$DIR/overlaid.png" count 'r > 0.9 && g > 0.9 && b < 0.1')
((yellow == 64 * 64)) || fail "the overlay shows $yellow of $((64 * 64)) pixels over the held screen"

say destroy
await_lines "$LOG" 'released' 1
live() {
  read_screen HEADLESS-2 "$DIR/live.png"
  (($(differing "$DIR/live.png" "$DIR/first-HEADLESS-2.png") > 0))
}
await_until 40 0.05 live || fail "the screen did not show the desktop again after destroy"
echo "two screens held and handed out; secure window black; desktop back after destroy"
