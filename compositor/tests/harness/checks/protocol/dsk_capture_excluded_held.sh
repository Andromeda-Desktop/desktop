#!/usr/bin/env bash
# Clearing set_capture_excluded waits for the commit it came with: while a fence or a timestamp holds that one, the
# surface still shows what was to be left out of captures.
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"

readonly LAYER_CLIENT="${ANDROMEDA_LAYER_CLIENT:-./build-debug/tests/layer-client}"
# The harness trusts binaries in its runtime directory, and a trusted andromeda-shell is the session shell.
readonly SHELL_LAYER="$ANDROMEDA_RUNTIME_DIR/shell-layer/andromeda-shell"
readonly LOG="$ANDROMEDA_RUNTIME_DIR/dsk-held.log"
readonly FIFO="$ANDROMEDA_RUNTIME_DIR/dsk-held.fifo"
readonly SHOT="$ANDROMEDA_RUNTIME_DIR/dsk-held.png"

mkdir -p "${SHELL_LAYER%/*}"
cp "$LAYER_CLIENT" "$SHELL_LAYER"
mkfifo "$FIFO"
exec {control_fd}<> "$FIFO"
LAYER_DSK_VERSION=36 LAYER_CONTROL=1 "$SHELL_LAYER" HEADLESS-1 40 <&"$control_fd" > "$LOG" 2>&1 &
trap 'kill "$!" 2> /dev/null || true' EXIT
await_lines "$LOG" ready 1

# Prints how many of the 8000 pixels of a strip inside the bar a fresh screenshot shows in the bar's blue.
bar_pixels() {
  "$ANDROMEDA" settle > /dev/null
  grim -o HEADLESS-1 "$SHOT"
  "$ANDROMEDA_PIXEL_PROBE" "$SHOT" count 'b > 0.55 && b < 0.7 && r < 0.2 && g < 0.3' "400x20+100+10"
}

printf 'color blue FF2040A0\n' >&"$control_fd"
await_lines "$LOG" 'done blue ' 1
printf 'dsk-exclude hide 1\n' >&"$control_fd"
await_lines "$LOG" 'done hide ' 1
printf 'dsk-exclude show 0 2\n' >&"$control_fd"
sleep 0.3 # real time: nothing tells when the compositor has the held commit
held=$(bar_pixels)
if grep -q '^done show ' "$LOG"; then
  echo "the commit that clears the exclusion was not held"
  exit 1
fi
if ((held != 0)); then
  echo "a held commit already cleared the exclusion: $held of 8000 pixels show the bar"
  exit 1
fi
await_lines "$LOG" 'done show ' 1
applied=$(bar_pixels)
if ((applied < 7000)); then
  echo "the bar stays out of screenshots once the held commit applied: $applied of 8000 pixels show it"
  exit 1
fi
