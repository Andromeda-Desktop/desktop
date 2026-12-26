#!/usr/bin/env bash
# harness: outputs=1
# A surface of dsk_surface_v1.set_capture_excluded is not in a still: the picture shows what lies under it.
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"
fail() { echo "$1"; exit 1; }

readonly DIR="$ANDROMEDA_RUNTIME_DIR/still-excluded"
# The harness trusts binaries in its runtime directory, and a trusted andromeda-shell is the session shell.
readonly SHELL_LAYER="$DIR/bin/andromeda-shell"
mkdir -p "$DIR/bin"
cp "${ANDROMEDA_LAYER_CLIENT:-./build-debug/tests/layer-client}" "$SHELL_LAYER"
pids=()
trap 'kill "${pids[@]}" 2> /dev/null || true' EXIT

cat >> "$ANDROMEDA_CONFIG" << 'CONFIG'

[animation]
enabled = false

[colors]
backdrop = "#FFFFFFFF"
CONFIG
"$ANDROMEDA" msg config-reload > /dev/null

mkfifo "$DIR/layer" "$DIR/control"
exec {layer}<> "$DIR/layer" {control}<> "$DIR/control"
LAYER_DSK_VERSION=36 LAYER_CONTROL=1 "$SHELL_LAYER" HEADLESS-1 40 <&"$layer" > "$DIR/layer.log" 2>&1 &
pids+=($!)
await_lines "$DIR/layer.log" ready 1
STILL_DIR="$DIR" "$ANDROMEDA_STILL_CLIENT" <&"$control" > "$DIR/still.log" 2>&1 &
pids+=($!)
await_lines "$DIR/still.log" 'ready' 1

# layer <command>: one control command of the bar, answered with its label.
layer() {
  printf '%s\n' "$*" >&"$layer"
  await_lines "$DIR/layer.log" "done $2 " 1
}

# still <number>: takes a still, ends it, and prints the "<blue> <white>" pixels of the bar's strip in its picture.
still() {
  printf 'still shm\n' >&"$control"
  await_lines "$DIR/still.log" "still $1 done" 1 > /dev/null || fail "no still: $(cat "$DIR/still.log")"
  printf 'destroy\n' >&"$control"
  "$ANDROMEDA_PIXEL_PROBE" "$DIR/frame-HEADLESS-1.png" count 'b > 0.5 && r < 0.3' 'r > 0.95 && g > 0.95 && b > 0.95' \
    400x20+100+10
  "$ANDROMEDA" settle > /dev/null
}

layer color plain FF2040A0
"$ANDROMEDA" settle > /dev/null
read -r blue white < <(still 1)
((blue > 7000)) || fail "the bar is not in a still: $blue blue, $white white of 8000 pixels"
layer dsk-exclude hide 1
read -r blue white < <(still 2)
((blue == 0 && white > 7000)) || fail "an excluded bar is in a still: $blue blue, $white white of 8000 pixels"
layer dsk-exclude show 0
read -r blue white < <(still 3)
((blue > 7000)) || fail "the bar stays out of stills after set_capture_excluded 0: $blue of 8000 pixels blue"
