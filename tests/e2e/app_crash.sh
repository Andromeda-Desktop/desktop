#!/usr/bin/env bash
# A crash of a program that is not the compositor or the shell leaves a report too (protocol/crash_capture.h). Each of
# the Viewer, the Player, Time and the file indexer gets a SIGSEGV. Fails when one:
#   - writes no report, or one without its name, the signal, a backtrace, the build ID of its binary or its last log lines,
#   - names the file that was open, with ANDROMEDA_LOG_PRIVATE off as on a user's PC, or
#   - does not die of the signal, which systemd-coredump needs to see.
# Writes the reports and the app logs to $OUT (default ./artifacts/app-crash).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/app-crash}
source "$(dirname "$0")/lib.sh"
rm -rf "$OUT"; mkdir -p "$OUT"
VIEWER=${VIEWER:-$ROOT/apps/viewer/build/andromeda-viewer}
PLAYER=${PLAYER:-$ROOT/apps/player/build/andromeda-player}
TIME=${TIME:-$ROOT/apps/time/build/andromeda-time}
INDEX=${INDEX:-$ROOT/indexer/build/andromeda-index}
boot_headless 1

fail() { echo "FAIL: $*" >&2; exit 1; }
HOME_DIR=$RUNTIME/home
CRASHES=$HOME_DIR/.local/state/andromeda/crashes
mkdir -p "$HOME_DIR/Documents"
echo "a page" > "$HOME_DIR/Documents/Tax return.txt"
ffmpeg -loglevel error -f lavfi -i testsrc=size=320x240:rate=25 -t 5 "$HOME_DIR/Documents/Tax video.mkv"
bus_info=$(dbus-daemon --config-file="$ROOT/tests/e2e/private-bus.conf" --fork --print-address=1 --print-pid=1)
BUS=$(sed -n 1p <<< "$bus_info")
BUS_PID=$(sed -n 2p <<< "$bus_info")
trap 'kill "$BUS_PID" 2> /dev/null || true; kill $(jobs -p) 2> /dev/null || true; wait 2> /dev/null; rm_runtime' EXIT

report_of() { ls "$CRASHES/$1"-2*-"$2".txt 2> /dev/null; }
written() { local file; file=$(report_of "$1" "$2") && grep -q '^log:$' "$file"; }
# crash NAME READY PROGRAM...: starts PROGRAM, waits for READY in its log and crashes it.
crash() {
  local name=$1 ready=$2 pid file rc=0
  shift 2
  spawn env -u ANDROMEDA_LOG_PRIVATE HOME="$HOME_DIR" XDG_STATE_HOME="$HOME_DIR/.local/state" XDG_CACHE_HOME="$HOME_DIR/.cache" \
    XDG_CONFIG_HOME="$HOME_DIR/.config" DBUS_SESSION_BUS_ADDRESS="$BUS" ANDROMEDA_LOG_LEVEL=debug "$@" > "$OUT/$name.log" 2>&1
  pid=$!
  poll_for 10 grep -q "$ready" "$OUT/$name.log" || fail "$name did not start: $(tail -n 5 "$OUT/$name.log")"
  kill -SEGV "$pid"
  poll_for 5 written "$name" "$pid" || fail "$name left no report: $(ls "$CRASHES" 2>&1; tail -n 5 "$OUT/$name.log")"
  file=$(report_of "$name" "$pid")
  cp "$file" "$OUT/"
  wait "$pid" || rc=$?
  [[ $rc == 139 ]] || fail "$name ended with $rc, not of the signal"
  local id
  id=$(readelf -n "$1" | sed -n 's/.*Build ID: //p')
  for line in "component: $name" "version: ." "signal: SIGSEGV (11)" "#0 0x"; do
    grep -q "^$line" "$file" || fail "$name: no '$line' in the report: $(head -n 20 "$file")"
  done
  grep -q " $id\$" "$file" || fail "$name: the build ID $id of its binary is missing: $(sed -n '/^modules:/,/^log:/p' "$file" | head -n 5)"
  # The indexer keeps no log.
  [[ $name == andromeda-index || -n $(sed '1,/^log:$/d' "$file") ]] || fail "$name: no log lines"
  ! grep -n "Tax" "$file" || fail "$name: the report names the user's file"
  echo "pass $name"
}

crash andromeda-viewer "first frame" "$VIEWER" "$HOME_DIR/Documents/Tax return.txt"
crash andromeda-player "first frame" "$PLAYER" "$HOME_DIR/Documents/Tax video.mkv"
crash andromeda-time "first frame" "$TIME"
crash andromeda-index " files, " "$INDEX" serve "$HOME_DIR/Documents"
echo PASS
