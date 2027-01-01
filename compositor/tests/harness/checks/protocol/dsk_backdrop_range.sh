#!/usr/bin/env bash
# dsk_surface_v1.backdrop_range: the darkest and the brightest part under a long surface, for the frost of a bare bar.
# Fails when an even backdrop has a range, a part as wide as a menu title is missed wherever it lies between the samples,
# or the range of a wallpaper that changes the ink goes ahead of the brightness that changes it.
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"

readonly LAYER_CLIENT="${ANDROMEDA_LAYER_CLIENT:-./build-debug/tests/layer-client}"
readonly LOG="$ANDROMEDA_RUNTIME_DIR/dsk-range.log"
readonly FIFO="$ANDROMEDA_RUNTIME_DIR/dsk-range.fifo"

printf '\n[animation]\nenabled = false\n\n[colors]\nbackdrop = "#000000FF"\n' >> "$ANDROMEDA_CONFIG"
"$ANDROMEDA" msg config-reload > /dev/null

pids=()
trap 'kill "${pids[@]}" 2> /dev/null || true' EXIT
mkfifo "$FIFO"
exec {control_fd}<> "$FIFO"
# Each line gets the µs it came at, behind it.
stamped() { while read -r line; do printf '%s @%s\n' "$line" "${EPOCHREALTIME/[.,]/}"; done; }
LAYER_DSK_VERSION=42 LAYER_CONTROL=1 "$LAYER_CLIENT" HEADLESS-1 100 <&"$control_fd" > >(stamped > "$LOG") 2>&1 &
pids+=($!)
await_lines "$LOG" ready 1

layer() {
  local label
  read -r _ label _ <<< "$1"
  printf '%s\n' "$1" >&"$control_fd"
  await_lines "$LOG" "done $label " 1
}
range() { grep '^dsk-range ' "$LOG" | tail -n1 | cut -d' ' -f2,3; }
reads() { range | awk "{ darkest = \$1; brightest = \$2; exit !($1) }"; }
expect_range() {
  await_until 100 0.05 reads "$1" || {
    echo "$2: range $(range), want $1"
    exit 1
  }
}
backdrop() {
  sed -i "s/^backdrop = .*/backdrop = \"$1\"/" "$ANDROMEDA_CONFIG"
  "$ANDROMEDA" msg config-reload > /dev/null
}

layer "color plain 00000000"
layer "dsk-probe on 1"
expect_range 'brightest < 0.1' "an even black backdrop"

# The range and the brightness that turns the ink come together, 150 ms after the backdrop.
backdrop "#FFFFFFFF"
expect_range 'darkest > 0.9' "an even white backdrop"
await_lines "$LOG" "dsk-luminance " 2
apart=$(awk -F@ '/^dsk-range/ { r = $2 } /^dsk-luminance/ { l = $2 } END { print int((l > r ? l - r : r - l) / 1000) }' "$LOG")
if ((apart > 75)); then
  echo "the range and the brightness of a new ink came $apart ms apart"
  exit 1
fi
backdrop "#808080FF"
expect_range 'brightest - darkest < 0.03 && brightest < 0.7' "an even grey backdrop"
backdrop "#000000FF"
expect_range 'brightest < 0.1' "the even black backdrop again"

# A white part 100 px wide at x 600, with the samples at other places over it each time.
layer "color make-source-white FFFFFFFF"
layer "source title 600 0"
await_lines "$LOG" "source-mapped" 1
layer "color clear-again 00000000"
for left in 0 7 13 19 26 33; do
  layer "dsk-probe-rect beside-$left 0 0 400 24"
  expect_range 'brightest < 0.3' "the black left of the white part"
  layer "dsk-probe-rect over-$left $left 0 1200 24"
  expect_range 'darkest < 0.1 && brightest > 0.7' "a white part on black, measured from x $left"
done
echo "ok: $(range), ink and range $apart ms apart"
