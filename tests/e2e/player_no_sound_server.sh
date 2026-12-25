#!/usr/bin/env bash
# The Player plays a video on a PC where no sound server runs. PipeWire's library can wait for good when mpv gives up on
# a server that is not there; a shim (pipewire_stop_shim.c) makes it wait every time. Fails when the Player:
#   - does not report Playing over MPRIS, or its position does not move, or
#   - no longer answers after that, or stops PipeWire's thread at all.
# Writes the app log to $OUT (default ./artifacts/player-no-sound-server).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/player-no-sound-server}
source "$(dirname "$0")/lib.sh"
rm -rf "$OUT"; mkdir -p "$OUT"
PLAYER=${PLAYER:-$ROOT/apps/player/build/andromeda-player}
CLIP=$RUNTIME/clip.mkv
cc -shared -fPIC -O2 -o "$RUNTIME/pipewire-stop.so" "$(dirname "$0")/pipewire_stop_shim.c"
ffmpeg -loglevel error -f lavfi -i testsrc=size=320x240:rate=25 -f lavfi -i sine=frequency=440 -t 60 \
  -c:v libx264 -preset ultrafast -c:a aac "$CLIP"
boot_headless 1

fail() { echo "FAIL: $*: $(tail -n 5 "$OUT/player.log")" >&2; exit 1; }
mpris() { # property
  DBUS_SESSION_BUS_ADDRESS=$BUS_ADDRESS gdbus call --session --timeout 2 -d org.mpris.MediaPlayer2.andromeda.Player \
    -o /org/mpris/MediaPlayer2 -m org.freedesktop.DBus.Properties.Get org.mpris.MediaPlayer2.Player "$1" 2> /dev/null
}
playing() { mpris PlaybackStatus | grep -q "'Playing'"; }
past() { local us; us=$(mpris Position | grep -oE '[0-9]+' | tail -n 1); [[ -n $us ]] && ((us > $1)); }

# No PipeWire socket is in $RUNTIME; the variables would lead to the one of this machine.
spawn env -u PIPEWIRE_REMOTE -u PIPEWIRE_RUNTIME_DIR -u PULSE_SERVER DBUS_SESSION_BUS_ADDRESS="$BUS_ADDRESS" \
  ANDROMEDA_LOG_LEVEL=debug LD_PRELOAD="$RUNTIME/pipewire-stop.so" "$PLAYER" "$CLIP" > "$OUT/player.log" 2>&1
wait_for "the video did not start" playing
wait_for "the video does not move" past 1000000
wait_for "the video stopped moving" past 3000000
! grep "pipewire-shim" "$OUT/player.log" || fail "the Player reached PipeWire"
echo PASS
