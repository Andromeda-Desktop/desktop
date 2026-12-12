#!/usr/bin/env bash
# measure.sh CLIP [fullscreen]: plays CLIP in the Player in a headless session (1920x1200), prints mpv drop counters,
# the decoder in use and the app loop's D-Bus response time while playing and paused.
# PLAYER=<binary> (default the installed one). NESTED_PARENT=<socket> runs the output as a window on the live session.
set -euo pipefail
CLIP=$(realpath "$1")
MODE=${2:-window}
OUT=${OUT:-/var/tmp/player-lag/out-$(basename "$CLIP" .mp4)-$MODE}
source "$(cd "$(dirname "$0")/../../../.." && pwd)/tests/e2e/lib.sh"
PLAYER=${PLAYER:-/usr/bin/andromeda-player}
boot_headless 1
HOME_DIR=$RUNTIME/home
SOCK=$RUNTIME/mpv.sock
mkdir -p "$HOME_DIR"
bus_info=$(dbus-daemon --config-file="$ROOT/tests/e2e/private-bus.conf" --fork --print-address=1 --print-pid=1)
BUS=$(sed -n 1p <<< "$bus_info")
BUS_PID=$(sed -n 2p <<< "$bus_info")
trap 'kill "$BUS_PID" 2> /dev/null || true; rm_runtime' EXIT
run env DBUS_SESSION_BUS_ADDRESS="$BUS" HOME="$HOME_DIR" XDG_STATE_HOME="$HOME_DIR/.local/state" \
  XDG_CONFIG_HOME="$HOME_DIR/.config" ANDROMEDA_PLAYER_MPV_OPTIONS="input-ipc-server=$SOCK,ao=null" \
  "$PLAYER" "$CLIP" > "$OUT/player.log" 2>&1 &
if [[ $MODE == fullscreen ]]; then
  "$ROOT/tools/wait.sh" --file "$SOCK" --timeout 10 > /dev/null 2>&1 || true
  sleep 1.5
  DBUS_SESSION_BUS_ADDRESS=$BUS gdbus call --session -d dev.andromeda.Player -o /dev/andromeda/Player \
    -m org.freedesktop.Application.ActivateAction view.fullscreen "[]" '{}' > /dev/null
  sleep 1
fi
/usr/bin/python3 -I "$(dirname "$0")/probe.py" "$SOCK" 8 "$BUS"
