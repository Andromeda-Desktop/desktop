#!/usr/bin/env bash
# Player: what the bar, the control center and the lock screen get about the music (MPRIS).
# Fails when:
#   - a song of the library comes without its artist, album, number or cover,
#   - a song from outside the library comes without the artist and the cover in its own file, or a video with a cover,
#   - Shuffle or LoopStatus cannot be set, are not announced, or do not reach the player.
# Writes player.log and signals.log to $OUT (default ./artifacts/player-now-playing).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/player-now-playing}
source "$(dirname "$0")/lib.sh"
PLAYER=${PLAYER:-$ROOT/apps/player/build/andromeda-player}
APP=dev.andromeda.Player
HOME_DIR=$RUNTIME/home
MUSIC=$HOME_DIR/Music
boot_headless 1
fail() { echo "FAIL: $*"; exit 1; }

mkdir -p "$MUSIC/Album" "$HOME_DIR/.config"
printf 'XDG_MUSIC_DIR="%s"\n' "$MUSIC" > "$HOME_DIR/.config/user-dirs.dirs"
ffmpeg -y -loglevel error -f lavfi -i "color=c=0xC96F3B:s=200x200" -frames:v 1 "$MUSIC/Album/cover.png"
for n in 1 2 3; do
  ffmpeg -y -loglevel error -f lavfi -i "sine=frequency=$((n * 220)):duration=30" -c:a flac -metadata title="Track $n" \
    -metadata artist="Mina Rai" -metadata album="Test Album" -metadata track=$n "$MUSIC/Album/0$n.flac"
done
ffmpeg -y -loglevel error -f lavfi -i "sine=frequency=500:duration=30" -i "$MUSIC/Album/cover.png" -map 0 -map 1 -c:a flac -c:v copy \
  -disposition:v attached_pic -metadata title="Loose song" -metadata artist="Björk Lind" -metadata album="Norrsken" "$HOME_DIR/loose.flac"
ffmpeg -y -loglevel error -f lavfi -i testsrc=size=320x240:rate=25 -f lavfi -i sine=frequency=440 -t 30 \
  -c:v libx264 -preset ultrafast -c:a aac "$HOME_DIR/clip.mkv"

bus_info=$(dbus-daemon --config-file="$ROOT/tests/e2e/private-bus.conf" --fork --print-address=1 --print-pid=1)
BUS=$(sed -n 1p <<< "$bus_info")
BUS_PID=$(sed -n 2p <<< "$bus_info")
trap 'kill "$BUS_PID" 2> /dev/null || true; kill $(jobs -p) 2> /dev/null || true; wait 2> /dev/null; rm_runtime' EXIT
WAIT_S=10
logged() { sed 's/\x1b\[[0-9;]*m//g' "$OUT/player.log" | grep -qF "$1"; }
announced() { grep -qF "$1" "$OUT/signals.log"; }
prop() { # Get|Set property [value]
  DBUS_SESSION_BUS_ADDRESS=$BUS gdbus call --session -d org.mpris.MediaPlayer2.andromeda.Player \
    -o /org/mpris/MediaPlayer2 -m "org.freedesktop.DBus.Properties.$1" org.mpris.MediaPlayer2.Player "${@:2}" 2> /dev/null
}
is() { prop Get "$1" | grep -qF "<$2>"; }
meta() { prop Get Metadata | grep -qF "$1"; }
open_uri() {
  DBUS_SESSION_BUS_ADDRESS=$BUS gdbus call --session -d org.mpris.MediaPlayer2.andromeda.Player \
    -o /org/mpris/MediaPlayer2 -m org.mpris.MediaPlayer2.Player.OpenUri "file://$1" > /dev/null
}

run env DBUS_SESSION_BUS_ADDRESS="$BUS" HOME="$HOME_DIR" XDG_CONFIG_HOME="$HOME_DIR/.config" \
  XDG_STATE_HOME="$HOME_DIR/.local/state" XDG_CACHE_HOME="$HOME_DIR/.cache" ANDROMEDA_LOG_LEVEL=debug \
  ANDROMEDA_PLAYER_MPV_OPTIONS="ao=null" "$PLAYER" > "$OUT/player.log" 2>&1 &
wait_for "the library did not list the album" logged "library: 1 albums, 3 tracks"
DBUS_SESSION_BUS_ADDRESS=$BUS gdbus monitor --session -d org.mpris.MediaPlayer2.andromeda.Player > "$OUT/signals.log" 2>&1 &
DBUS_SESSION_BUS_ADDRESS=$BUS gdbus call --session -d "$APP" -o /dev/andromeda/Player \
  -m org.freedesktop.Application.ActivateAction library.play-album "[<'Test Album'>]" '{}' > /dev/null
wait_for "no title" meta "'xesam:title': <'Track 1'>"
wait_for "no artist" meta "'xesam:artist': <['Mina Rai']>"
wait_for "no album" meta "'xesam:album': <'Test Album'>"
wait_for "no number" meta "'xesam:trackNumber': <1>"
wait_for "no cover" meta "'mpris:artUrl': <'file://$MUSIC/Album/cover.png'>"
wait_for "the cover was not announced" announced "mpris:artUrl"
echo "PASS a song of the library with its artist, album, number and cover"

wait_for "shuffle is on by itself" is Shuffle false
prop Set Shuffle "<true>" > /dev/null
wait_for "shuffle did not go on" is Shuffle true
wait_for "shuffle was not announced" announced "'Shuffle': <true>"
prop Set Shuffle "<false>" > /dev/null
wait_for "shuffle did not go off" is Shuffle false
for loop in Playlist Track None; do
  prop Set LoopStatus "<'$loop'>" > /dev/null
  wait_for "repeat did not become $loop" is LoopStatus "'$loop'"
  wait_for "repeat $loop was not announced" announced "'LoopStatus': <'$loop'>"
done
echo "PASS shuffle and repeat"

open_uri "$HOME_DIR/loose.flac"
wait_for "the song from outside did not open" meta "'xesam:title': <'Loose song'>"
wait_for "the song from outside has no artist" meta "'xesam:artist': <['Björk Lind']>"
wait_for "the song from outside has no cover" meta "'mpris:artUrl': <'file://$HOME_DIR/.cache/andromeda/player/art/"
echo "PASS a song from outside the library"
open_uri "$HOME_DIR/clip.mkv"
wait_for "the video did not open" meta "'xesam:url': <'file://$HOME_DIR/clip.mkv'>"
sleep 0.5
if meta "mpris:artUrl"; then fail "the video kept the cover of the song"; fi
echo "PASS a video without a cover"
