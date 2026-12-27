#!/usr/bin/env bash
# Player: what was set for a video ends with it. A clip repeats itself at 1.5×, then an album is played, then the clip
# and one song from outside.
# Fails when:
#   - the album repeats its first song, or plays at the speed of the video,
#   - a song opened from outside plays at the speed of the video before it.
# Writes player.log to $OUT (default ./artifacts/player-music-after-video).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/player-music-after-video}
source "$(dirname "$0")/lib.sh"
PLAYER=${PLAYER:-$ROOT/apps/player/build/andromeda-player}
APP=dev.andromeda.Player
HOME_DIR=$RUNTIME/home
MUSIC=$HOME_DIR/Music
boot_headless 1

mkdir -p "$MUSIC/Album" "$HOME_DIR/.config"
printf 'XDG_MUSIC_DIR="%s"\n' "$MUSIC" > "$HOME_DIR/.config/user-dirs.dirs"
ffmpeg -y -loglevel error -f lavfi -i testsrc=size=320x240:rate=25 -f lavfi -i sine=frequency=440 -t 20 \
  -c:v libx264 -preset ultrafast -c:a aac "$HOME_DIR/clip.mkv"
for n in 1 2; do
  ffmpeg -y -loglevel error -f lavfi -i "sine=frequency=$((n * 220)):duration=3" -c:a flac -metadata title="Track $n" \
    -metadata artist=Andromeda -metadata album="Test Album" -metadata track=$n "$MUSIC/Album/0$n.flac"
done

bus_info=$(dbus-daemon --config-file="$ROOT/tests/e2e/private-bus.conf" --fork --print-address=1 --print-pid=1)
BUS=$(sed -n 1p <<< "$bus_info")
BUS_PID=$(sed -n 2p <<< "$bus_info")
trap 'kill "$BUS_PID" 2> /dev/null || true; kill $(jobs -p) 2> /dev/null || true; wait 2> /dev/null; rm_runtime' EXIT
WAIT_S=10
logged() { sed 's/\x1b\[[0-9;]*m//g' "$OUT/player.log" | grep -qF "$1"; }
prop() { # Get|Set property [value]
  DBUS_SESSION_BUS_ADDRESS=$BUS gdbus call --session -d org.mpris.MediaPlayer2.andromeda.Player \
    -o /org/mpris/MediaPlayer2 -m "org.freedesktop.DBus.Properties.$1" org.mpris.MediaPlayer2.Player "${@:2}" 2> /dev/null
}
is() { prop Get "$1" | grep -qF "<$2>"; }
title() { prop Get Metadata | grep -qF "'xesam:title': <'$1'>"; }
open_uri() {
  DBUS_SESSION_BUS_ADDRESS=$BUS gdbus call --session -d org.mpris.MediaPlayer2.andromeda.Player \
    -o /org/mpris/MediaPlayer2 -m org.mpris.MediaPlayer2.Player.OpenUri "file://$1" > /dev/null
}
video_at_speed() {
  open_uri "$HOME_DIR/clip.mkv"
  wait_for "the clip did not open" title clip.mkv
  prop Set Rate "<1.5>" > /dev/null
  wait_for "the clip did not go to 1.5×" is Rate 1.5
}

# loop-file is what "Repeat: One" in the menu of a video sets.
run env DBUS_SESSION_BUS_ADDRESS="$BUS" HOME="$HOME_DIR" XDG_CONFIG_HOME="$HOME_DIR/.config" \
  XDG_STATE_HOME="$HOME_DIR/.local/state" XDG_CACHE_HOME="$HOME_DIR/.cache" ANDROMEDA_LOG_LEVEL=debug \
  ANDROMEDA_PLAYER_MPV_OPTIONS="ao=null,loop-file=inf" "$PLAYER" > "$OUT/player.log" 2>&1 &
wait_for "the library did not list the album" logged "library: 1 albums, 2 tracks"
video_at_speed
DBUS_SESSION_BUS_ADDRESS=$BUS gdbus call --session -d "$APP" -o /dev/andromeda/Player \
  -m org.freedesktop.Application.ActivateAction library.play-album "[<'Test Album'>]" '{}' > /dev/null
wait_for "the album did not start" logged "now playing Track 1"
wait_for "the album plays at the speed of the video" is Rate 1.0
wait_for "the album repeats its first song" logged "now playing Track 2"
echo "PASS an album after a repeated video at 1.5×"
video_at_speed
open_uri "$MUSIC/Album/02.flac"
wait_for "the song did not open" title "Track 2"
wait_for "the song plays at the speed of the video" is Rate 1.0
echo "PASS a song after a video at 1.5×"
