#!/usr/bin/env bash
# dsk_surface_manager_v1.interface_scale (v39): nothing before the shell names a scale, then the scale to every client at
# once and to a new one on bind. A shell that goes away takes nothing back, and one that returns with the same scale
# sends nothing.
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"

readonly DESKTOP=${ANDROMEDA_DESKTOP_CLIENT:-./build-debug/tests/desktop-client}
readonly LAYER_CLIENT="${ANDROMEDA_LAYER_CLIENT:-./build-debug/tests/layer-client}"
readonly EARLY="$ANDROMEDA_RUNTIME_DIR/scale-early.log"
readonly LATE="$ANDROMEDA_RUNTIME_DIR/scale-late.log"
readonly OLD="$ANDROMEDA_RUNTIME_DIR/scale-old.log"
readonly SHELL_LOG="$ANDROMEDA_RUNTIME_DIR/scale-shell.log"
pids=()
trap 'kill "${pids[@]}" 2> /dev/null || true' EXIT

client() { # VERSION LOG
  LAYER_DSK_VERSION=$1 "$LAYER_CLIENT" HEADLESS-1 40 > "$2" 2>&1 &
  pids+=($!)
  await_lines "$2" ready 1
}
shell_names() { # SCALE
  : > "$SHELL_LOG"
  "$DESKTOP" layer-hold style appearance.ui_scale "$1" > "$SHELL_LOG" 2>&1 &
  shell_pid=$!
  pids+=("$shell_pid")
  await_lines "$SHELL_LOG" ready 1
}
scales() { sed -n 's/^dsk-interface-scale //p' "$1" | paste -sd' '; }
expect() { # LOG WANT WHAT
  [[ $(scales "$1") == "$2" ]] || { echo "$3: got '$(scales "$1")', want '$2'"; exit 1; }
}

client 39 "$EARLY"
client 38 "$OLD"
expect "$EARLY" "" "a scale came before the shell named one"

shell_names 1.25
await_lines "$EARLY" 'dsk-interface-scale 12500' 1
kill "$shell_pid"
wait "$shell_pid" 2> /dev/null || true
client 39 "$LATE"
expect "$LATE" 12500 "a client that binds while the shell is away"

shell_names 1.25
kill "$shell_pid"
wait "$shell_pid" 2> /dev/null || true
shell_names 1.5
await_lines "$EARLY" 'dsk-interface-scale 15000' 1
await_lines "$LATE" 'dsk-interface-scale 15000' 1
expect "$EARLY" "12500 15000" "a client that lived through two shell restarts"
expect "$LATE" "12500 15000" "the later client"
expect "$OLD" "" "a client of version 38"
