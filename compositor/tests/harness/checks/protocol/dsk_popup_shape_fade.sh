#!/usr/bin/env bash
# A shell popup's glass shape runs the animations its client hands over: an opacity fade on a popup's dsk_shape_v1
# starts and finishes with no further commit from the client.
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"

readonly LAYER_CLIENT="${ANDROMEDA_LAYER_CLIENT:-./build-debug/tests/layer-client}"
readonly LOG="$ANDROMEDA_RUNTIME_DIR/dsk-popup-shape-fade.log"
readonly FIFO="$ANDROMEDA_RUNTIME_DIR/dsk-popup-shape-fade.fifo"
readonly SPRING_STANDARD=1

if [[ ! -x $LAYER_CLIENT ]]; then
  echo "required harness clients are not built"
  exit 1
fi

mkfifo "$FIFO"
exec {control_fd}<> "$FIFO"
LAYER_DSK_VERSION=27 LAYER_CONTROL=1 "$LAYER_CLIENT" HEADLESS-1 40 <&"$control_fd" > "$LOG" 2>&1 &
client_pid=$!
trap 'kill "$client_pid" 2> /dev/null || true' EXIT
await_lines "$LOG" ready 1

printf 'popup menu 100\n' >&"$control_fd"
await_lines "$LOG" popup-mapped 1
await_lines "$LOG" "done menu" 1 # the client takes one command at a time

printf 'popup-fade fade 7 %d\n' "$SPRING_STANDARD" >&"$control_fd"
await_lines "$LOG" "popup-shape-started 7" 1
await_lines "$LOG" "popup-shape-done 7 0" 1
echo "the popup's shape fade started and finished in the compositor"
