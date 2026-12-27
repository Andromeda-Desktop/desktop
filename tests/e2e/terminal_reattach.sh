#!/usr/bin/env bash
# A session whose Terminal died comes back with its folder, also when the holder's stored snapshot already covers the
# prompt that reported it. Fails when:
#   - the first Terminal does not save the folder the shell went to,
#   - the shell or its running command does not outlive the killed Terminal,
#   - the next Terminal does not know the session's folder: its sidebar row had no name.
# Writes terminal-1.log, terminal-2.log, state.json and after.png (the row says what runs) to $OUT
# (default ./artifacts/terminal-reattach).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/terminal-reattach}
source "$(dirname "$0")/lib.sh"
TERMINAL_APP=${TERMINAL_APP:-$ROOT/apps/terminal/build/andromeda-terminal}
PTYD=${PTYD:-$ROOT/apps/terminal/build/andromeda-ptyd}
APP=dev.andromeda.Terminal
HOME_DIR=$RUNTIME/home
WORK=$HOME_DIR/work
STATE=$HOME_DIR/.local/state/andromeda/$APP/state.json
mkdir -p "$OUT" "$WORK"
printf 'PS1="\\w \\$ "\n' > "$HOME_DIR/.bashrc"
fail() { echo "FAIL: $*"; cp "$STATE" "$OUT/state.json" 2> /dev/null || true; run grim "$OUT/fail.png" || true; exit 1; }
boot_headless 1

bus_info=$(dbus-daemon --config-file="$ROOT/tests/e2e/private-bus.conf" --fork --print-address=1 --print-pid=1)
BUS=$(sed -n 1p <<< "$bus_info")
BUS_PID=$(sed -n 2p <<< "$bus_info")
trap 'kill "$BUS_PID" 2> /dev/null || true; kill $(jobs -p) 2> /dev/null || true; wait 2> /dev/null; rm_runtime' EXIT

# A snapshot after every output, so none of the marks before the crash are replayed.
"$PTYD" --socket "$RUNTIME/ptyd.sock" --snapshot-at 1 > "$OUT/ptyd.log" 2>&1 &
WAIT_S=10
wait_for "the holder made no socket" test -S "$RUNTIME/ptyd.sock"

win() { run "$ANDROMEDA" windows --json | jq -c "[.. | objects | select(.app_id? == \"$APP\")][0] // empty"; }
mapped() { w=$(win); [[ -n $w && $(jq .w <<< "$w") -gt 0 ]]; }
gone() { [[ -z $(win) ]]; }
start_terminal() {
  run env DBUS_SESSION_BUS_ADDRESS="$BUS" HOME="$HOME_DIR" XDG_DATA_HOME="$HOME_DIR/.local/share" \
    XDG_STATE_HOME="$HOME_DIR/.local/state" XDG_CONFIG_HOME="$HOME_DIR/.config" XDG_CACHE_HOME="$HOME_DIR/.cache" \
    ANDROMEDA_PTYD_SOCKET="$RUNTIME/ptyd.sock" SHELL=/bin/bash ANDROMEDA_LOG_LEVEL=debug \
    "$TERMINAL_APP" > "$OUT/terminal-$1.log" 2>&1 &
  wait_for "Terminal $1 did not map" mapped
  run "$ANDROMEDA" settle > /dev/null
}
folder_is() { [[ $(jq -r '.terminal.windows[0].sessions[0].cwd' "$STATE" 2> /dev/null) == "$1" ]]; }

start_terminal 1
wait_for "the shell did not report its first folder" folder_is "$HOME_DIR"
# A new wtype connection can lose its first key: leading spaces the shell ignores.
run wtype "  cd $WORK" -k Return
wait_for "Terminal 1 did not save the folder" folder_is "$WORK"
run wtype "  sleep 4321" -k Return
wait_for "the command did not start" pgrep -fx "sleep 4321"
job=$(pgrep -fx "sleep 4321")
sleep 1 # the snapshot after the command's start mark reaches the holder

kill -KILL "$(win | jq -r .pid)"
wait_for "the killed Terminal's window stayed" gone
kill -0 "$job" 2> /dev/null || fail "the running command died with the Terminal"
rm -f "$STATE"
start_terminal 2
wait_for "Terminal 2 does not know the folder of the session it took over" folder_is "$WORK"
kill -0 "$job" 2> /dev/null || fail "the running command died at the reattach"
sleep 1
run grim "$OUT/after.png"
cp "$STATE" "$OUT/state.json"
echo "PASS a reattached session keeps its folder"
