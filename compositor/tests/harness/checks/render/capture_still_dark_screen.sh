#!/usr/bin/env bash
# harness: outputs=2
# A screen that is switched off in the middle of a theme switch draws no more frames, so its fade never ends. A still
# waits only for the screens it takes, also when the last one it waits for goes dark.
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"
fail() { echo "$1"; exit 1; }

readonly DIR="$ANDROMEDA_RUNTIME_DIR/still-dark"
readonly LOG="$DIR/still.log"
readonly SHELL_LOG="$DIR/shell.log"
mkdir -p "$DIR"
pids=()
trap 'kill "${pids[@]}" 2> /dev/null || true' EXIT

mkfifo "$DIR/shell.fifo" "$DIR/control"
exec {shell}<> "$DIR/shell.fifo"
exec {control}<> "$DIR/control"
DESKTOP_CLIENT_SHELL_VERSION=7 "$ANDROMEDA_DESKTOP_CLIENT" shell-events <&"$shell" > "$SHELL_LOG" 2>&1 &
pids+=($!)
await_lines "$SHELL_LOG" ready 1
STILL_DIR="$DIR" "$ANDROMEDA_STILL_CLIENT" <&"$control" > "$LOG" 2>&1 &
pids+=($!)
await_lines "$LOG" 'ready' 1
say() { printf '%s\n' "$*" >&"$control"; }

# Dark before the still is asked for.
echo "freeze 1" >&"$shell"
await_lines "$SHELL_LOG" 'frozen 1' 1
"$ANDROMEDA" msg dpms-off:headless-2 > /dev/null
echo "thaw 1" >&"$shell"
"$ANDROMEDA" settle > /dev/null
say still
await_lines "$LOG" 'still 1 done' 1
grep -q '^still 1 frame HEADLESS-2 ' "$LOG" && fail "the still holds a screen that is off: $(cat "$LOG")"
say destroy
await_lines "$LOG" 'released' 1

# Dark while the still waits for the switch.
"$ANDROMEDA" msg dpms-on:headless-2 > /dev/null
"$ANDROMEDA" settle > /dev/null
echo "freeze 2" >&"$shell"
await_lines "$SHELL_LOG" 'frozen 2' 1
say still
"$ANDROMEDA" msg dpms-off:headless-2 > /dev/null
echo "thaw 2" >&"$shell"
await_lines "$LOG" 'still 2 done' 1
echo "a still does not wait for the theme fade of a dark screen"
