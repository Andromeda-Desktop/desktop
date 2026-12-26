#!/usr/bin/env bash
# A screen on which nothing changed shows the picture it has. A capture that starts then still gets a frame of its own:
# the picture on screen holds the surfaces that are left out of captures.
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"

readonly LAYER_CLIENT="${ANDROMEDA_LAYER_CLIENT:-./build-debug/tests/layer-client}"
# The harness trusts binaries in its runtime directory, and a trusted andromeda-shell is the session shell.
readonly SHELL_LAYER="$ANDROMEDA_RUNTIME_DIR/shell-layer/andromeda-shell"
readonly LOG="$ANDROMEDA_RUNTIME_DIR/dsk-still.log"
readonly FIFO="$ANDROMEDA_RUNTIME_DIR/dsk-still.fifo"
readonly SHOT="$ANDROMEDA_RUNTIME_DIR/dsk-still.png"
readonly CAST_LOG="$ANDROMEDA_RUNTIME_DIR/dsk-still-cast.log"

cat >> "$ANDROMEDA_CONFIG" <<'CONF'

[animation]
enabled = false

[colors]
backdrop = "#FFFFFFFF"
CONF
"$ANDROMEDA" msg config-reload > /dev/null

mkdir -p "${SHELL_LAYER%/*}"
cp "$LAYER_CLIENT" "$SHELL_LAYER"
pids=()
trap 'kill "${pids[@]}" 2> /dev/null || true' EXIT
mkfifo "$FIFO"
exec {control_fd}<> "$FIFO"
LAYER_DSK_VERSION=36 LAYER_CONTROL=1 "$SHELL_LAYER" HEADLESS-1 40 <&"$control_fd" > "$LOG" 2>&1 &
pids+=($!)
await_lines "$LOG" ready 1

layer() {
  local label
  read -r _ label _ <<< "$1"
  printf '%s\n' "$1" >&"$control_fd"
  await_lines "$LOG" "done $label " 1
}

layer "color plain FF2040A0"
layer "dsk-exclude hide 1"

for round in 1 2 3; do
  # Frames on which nothing changes, drawn for the pointer alone: they show the last picture again.
  "$ANDROMEDA_POINTER_CLIENT" 1280 720 move $((600 + round)) 400 > /dev/null
  "$ANDROMEDA" settle > /dev/null
  grim -o HEADLESS-1 "$SHOT"
  read -r blue white < <(
    "$ANDROMEDA_PIXEL_PROBE" "$SHOT" count 'b > 0.5 && r < 0.3' 'r > 0.95 && g > 0.95 && b > 0.95' "400x20+100+10"
  )
  if ((blue != 0 || white < 7000)); then
    echo "screenshot $round of a still screen shows an excluded bar: $blue blue, $white white of 8000 pixels"
    exit 1
  fi
  # The next round starts from a picture that no capture has read.
  layer "color round-$round FF2040A$round"
  "$ANDROMEDA" settle > /dev/null
done

# A screen cast that starts on the still screen.
CAPTURE_PIXELS=1 "$ANDROMEDA_CAPTURE_CLIENT" --output HEADLESS-1 > "$CAST_LOG" 2>&1 &
pids+=($!)
await_lines "$CAST_LOG" 'pixels HEADLESS-1 ' 1 > /dev/null
first=$(grep -m 1 '^pixels HEADLESS-1 ' "$CAST_LOG")
if [[ $first != *color=??ffffff* ]]; then
  echo "the first frame of a screen cast shows an excluded bar: $first"
  exit 1
fi
echo "three screenshots and a screen cast of a still screen leave the bar out"
