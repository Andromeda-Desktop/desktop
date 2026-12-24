#!/usr/bin/env bash
# Terminal, one pane over the whole window (Ctrl+Shift+M): the others wait behind it and come back in their places.
# Fails when:
#   - three panes do not show side by side after two splits,
#   - Ctrl+Shift+M does not leave one of three panes on screen, or does not bring the others back,
#   - what is typed into the full pane does not reach the shell that had the focus,
#   - Ctrl+Alt+Left in the full pane does not bring the panes back.
# Writes terminal.log, 1-panes.png, 2-full.png and 3-back.png to $OUT (default ./artifacts/terminal-full-pane).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/terminal-full-pane}
source "$(dirname "$0")/lib.sh"
TERMINAL_APP=${TERMINAL_APP:-$ROOT/apps/terminal/build/andromeda-terminal}
HOME_DIR=$RUNTIME/home
mkdir -p "$OUT" "$HOME_DIR"
fail() { echo "FAIL: $*"; run grim "$OUT/fail.png" || true; exit 1; }
boot_headless 1

bus_info=$(dbus-daemon --config-file="$ROOT/tests/e2e/private-bus.conf" --fork --print-address=1 --print-pid=1)
BUS=$(sed -n 1p <<< "$bus_info")
BUS_PID=$(sed -n 2p <<< "$bus_info")
trap 'kill "$BUS_PID" 2> /dev/null || true; kill $(jobs -p) 2> /dev/null || true; wait 2> /dev/null; rm_runtime' EXIT

# Every shell counts itself and writes what it reads to a file of its own.
cat > "$RUNTIME/test-shell" <<SH
#!/bin/sh
n=1; while ! mkdir "$RUNTIME/shell-\$n" 2> /dev/null; do n=\$((n + 1)); done
printf 'shell %s\r\n' "\$n"
while read -r line; do echo "\$line" >> "$RUNTIME/shell-\$n/typed"; echo "read \$line"; done
SH
chmod +x "$RUNTIME/test-shell"
run env DBUS_SESSION_BUS_ADDRESS="$BUS" HOME="$HOME_DIR" XDG_DATA_HOME="$HOME_DIR/.local/share" \
  XDG_STATE_HOME="$HOME_DIR/.local/state" XDG_CONFIG_HOME="$HOME_DIR/.config" XDG_CACHE_HOME="$HOME_DIR/.cache" \
  SHELL="$RUNTIME/test-shell" ANDROMEDA_LOG_LEVEL=debug "$TERMINAL_APP" > "$OUT/terminal.log" 2>&1 &
WAIT_S=10
mapped() { run "$ANDROMEDA" windows --json | jq -e '[.. | objects | select(.app_id? // "" | test("Terminal"))][0].w > 0' > /dev/null; }
wait_for "no Terminal window" mapped
wait_for "the first shell did not start" test -d "$RUNTIME/shell-1"
last() { [[ $(grep -oE 'shows [0-9]+ of [0-9]+ panes' "$OUT/terminal.log" | tail -n 1) == "shows $1 of $2 panes" ]]; }
chord() { run wtype -M ctrl -M shift -k "$1" -m shift -m ctrl; }

chord d
wait_for "Ctrl+Shift+D did not split" last 2 2
wait_for "the second shell did not start" test -d "$RUNTIME/shell-2"
chord e
wait_for "Ctrl+Shift+E did not split" last 3 3
wait_for "the third shell did not start" test -d "$RUNTIME/shell-3"
sleep 1
run grim "$OUT/1-panes.png"
chord m
wait_for "the pane did not fill the window" last 1 3
sleep 1
run grim "$OUT/2-full.png"
run wtype -k h -k i -k Return
wait_for "the full pane is not the one that had the focus" grep -qx hi "$RUNTIME/shell-3/typed"
chord m
wait_for "the other panes did not come back" last 3 3
sleep 1
run grim "$OUT/3-back.png"
echo "PASS one pane over the window, and back"

chord m
wait_for "the pane did not fill the window again" last 1 3
run wtype -M ctrl -M alt -k Left -m alt -m ctrl
wait_for "Ctrl+Alt+Left did not bring the panes back" last 3 3
echo "PASS moving between panes brings them back"
