#!/usr/bin/env bash
# Player: the library follows the Music folder while the Player runs.
# Fails when:
#   - an album copied in, a song written slowly, a song of a kind such as .wma or .aif, or a removed album
#     does not show without a restart,
#   - a playlist written by another program does not show,
#   - a scan without any change replaces the pages on screen.
# Writes player.log to $OUT (default ./artifacts/player-new-songs).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/player-new-songs}
source "$(dirname "$0")/lib.sh"
PLAYER=${PLAYER:-$ROOT/apps/player/build/andromeda-player}
HOME_DIR=$RUNTIME/home
MUSIC=$HOME_DIR/Music
boot_headless 1
fail() { echo "FAIL: $*"; exit 1; }

mkdir -p "$MUSIC" "$HOME_DIR/.config" "$HOME_DIR/in"
printf 'XDG_MUSIC_DIR="%s"\n' "$MUSIC" > "$HOME_DIR/.config/user-dirs.dirs"
song() { # file title album
  ffmpeg -y -loglevel error -f lavfi -i "sine=frequency=440:duration=3" -metadata title="$2" -metadata artist=Andromeda \
    -metadata album="$3" "$1"
}
mkdir "$MUSIC/First"
song "$MUSIC/First/01.flac" "One" "First"

bus_info=$(dbus-daemon --config-file="$ROOT/tests/e2e/private-bus.conf" --fork --print-address=1 --print-pid=1)
BUS=$(sed -n 1p <<< "$bus_info")
BUS_PID=$(sed -n 2p <<< "$bus_info")
trap 'kill "$BUS_PID" 2> /dev/null || true; kill $(jobs -p) 2> /dev/null || true; wait 2> /dev/null; rm_runtime' EXIT
WAIT_S=15
clean_log() { sed 's/\x1b\[[0-9;]*m//g' "$OUT/player.log"; }
library() { [[ $(clean_log | grep -oE "library: [0-9]+ albums, [0-9]+ tracks, [0-9]+ playlists" | tail -1) == "library: $1 albums, $2 tracks, $3 playlists" ]]; }
scans() { clean_log | grep -c "scan read"; }

run env DBUS_SESSION_BUS_ADDRESS="$BUS" HOME="$HOME_DIR" XDG_CONFIG_HOME="$HOME_DIR/.config" \
  XDG_STATE_HOME="$HOME_DIR/.local/state" XDG_CACHE_HOME="$HOME_DIR/.cache" ANDROMEDA_LOG_LEVEL=debug \
  ANDROMEDA_PLAYER_MPV_OPTIONS="ao=null" "$PLAYER" > "$OUT/player.log" 2>&1 &
wait_for "the library did not list the first album" library 1 1 0

mkdir -p "$HOME_DIR/in/Second"
song "$HOME_DIR/in/Second/01.wma" "Two" "Second"
song "$HOME_DIR/in/Second/02.aif" "Three" "Second"
cp -r "$HOME_DIR/in/Second" "$MUSIC/"
wait_for "the copied album does not show" library 2 3 0
echo "PASS an album copied in, with .wma and .aif"

song "$HOME_DIR/in/slow.flac" "Slow" "First"
{ head -c 9000; sleep 3; cat; } < "$HOME_DIR/in/slow.flac" > "$MUSIC/First/02.flac"
wait_for "the song written slowly does not show" library 2 4 0
echo "PASS a song written slowly"

mkdir "$MUSIC/Playlists"
printf '#EXTM3U\n../First/01.flac\n' > "$MUSIC/Playlists/Other.m3u8"
wait_for "the playlist of another program does not show" library 2 4 1
echo "PASS a playlist of another program"

sleep 3
before=$(scans)
shown=$(clean_log | grep -c "library: ")
touch "$MUSIC/First/notes.txt"
more() { (( $(scans) > before )); }
wait_for "a new file did not start a scan" more
sleep 0.5
[[ $(clean_log | grep -c "library: ") == "$shown" ]] || fail "a scan without a change replaced the library"
echo "PASS nothing moves without a change"

mv "$MUSIC/Second" "$HOME_DIR/in/away"
wait_for "the removed album still shows" library 1 2 1
echo "PASS an album taken away"
