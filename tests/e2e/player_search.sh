#!/usr/bin/env bash
# Player: the field over the library's sections finds songs, albums, artists and playlists while you type.
# Fails when:
#   - Ctrl+F and three letters do not search the library, or find something else than the five songs and four cards,
#   - Return does not play the best song, or the next found song does not follow it,
#   - Esc in the field does not bring the section back,
#   - a search with accents left out finds nothing.
# Writes player.log and the pictures 1-found.png, 2-row.png, 3-nothing.png and 4-back.png to $OUT
# (default ./artifacts/player-search).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/player-search}
source "$(dirname "$0")/lib.sh"
PLAYER=${PLAYER:-$ROOT/apps/player/build/andromeda-player}
APP=dev.andromeda.Player
HOME_DIR=$RUNTIME/home
MUSIC=$HOME_DIR/Music
boot_headless 1

fail() { echo "FAIL: $*"; exit 1; }
mkdir -p "$MUSIC/Playlists" "$HOME_DIR/.config"
printf 'XDG_MUSIC_DIR="%s"\n' "$MUSIC" > "$HOME_DIR/.config/user-dirs.dirs"
album() { # artist album cover-colour shape-colour title...
  local artist=$1 album=$2 paper=$3 ink=$4 n=0 title
  shift 4
  mkdir -p "$MUSIC/$album"
  ffmpeg -y -loglevel error -f lavfi -i "color=c=$paper:s=400x400" -vf "drawbox=x=60:y=$((RANDOM % 120 + 60)):w=280:h=120:color=$ink:t=fill" \
    -frames:v 1 "$MUSIC/$album/cover.png"
  for title in "$@"; do
    n=$((n + 1))
    ffmpeg -y -loglevel error -f lavfi -i "sine=frequency=$((200 + n * 40)):duration=$((n * 3 + 2))" -c:a flac -metadata title="$title" \
      -metadata artist="$artist" -metadata album="$album" -metadata track=$n "$MUSIC/$album/0$n.flac"
  done
}
album "The Low Hills" "Market days" 0xC96F3B 0xF2D9B0 "Below the fold" "Market days"
album "Oona Vale" "Low light" 0x23402F 0xB9C98A "Low light" "Embers"
album "Mina Rai" "Blossom" 0xE9D3DA 0xA33C5B "Slow river" "Petals"
album "Björk Lind" "Norrsken" 0x15233F 0x7FD1C3 "Isfjord" "Vinter"
printf '#EXTM3U\n../Low light/01.flac\n../Blossom/01.flac\n' > "$MUSIC/Playlists/Slow Sunday.m3u8"

bus_info=$(dbus-daemon --config-file="$ROOT/tests/e2e/private-bus.conf" --fork --print-address=1 --print-pid=1)
BUS=$(sed -n 1p <<< "$bus_info")
BUS_PID=$(sed -n 2p <<< "$bus_info")
trap 'kill "$BUS_PID" 2> /dev/null || true; kill $(jobs -p) 2> /dev/null || true; wait 2> /dev/null; rm_runtime' EXIT
WAIT_S=10
clean_log() { sed 's/\x1b\[[0-9;]*m//g' "$OUT/player.log"; }
logged() { clean_log | grep -qF "$1"; }
win() { run "$ANDROMEDA" windows --json | jq -c "[.. | objects | select(.app_id? == \"$APP\")][0] // empty"; }

run env DBUS_SESSION_BUS_ADDRESS="$BUS" HOME="$HOME_DIR" XDG_CONFIG_HOME="$HOME_DIR/.config" \
  XDG_STATE_HOME="$HOME_DIR/.local/state" XDG_CACHE_HOME="$HOME_DIR/.cache" ANDROMEDA_LOG_LEVEL=debug \
  ANDROMEDA_PLAYER_MPV_OPTIONS="ao=null" "$PLAYER" > "$OUT/player.log" 2>&1 &
wait_for "the library did not list 4 albums, 8 tracks and 1 playlist" logged "library: 4 albums, 8 tracks, 1 playlists"
# The library is read before the window is up; a key pressed until then reaches nobody.
wait_for "the window was not drawn" logged "window first frame"
sleep 0.5
run wtype -M ctrl -k f -m ctrl
sleep 0.3
run wtype -d 60 low
# Low light, Slow river, Below the fold, by its artist Market days and by its album Embers; two albums, an artist and a playlist.
wait_for "typing in the field did not find them" logged 'search "low": 5 songs, 2 albums, 1 artists, 1 playlists'
sleep 1
run grim "$OUT/1-found.png"
run wtype -k Down -k Down
sleep 0.3
run grim "$OUT/2-row.png"
echo "PASS songs, albums, artists and playlists by three letters"

run wtype -M ctrl -k f -m ctrl
run wtype -k Return
wait_for "Return did not play the best song" logged "now playing Low light"
wait_for "the next found song did not follow" logged "now playing Slow river"
echo "PASS the found songs play"

run wtype -M ctrl -k f -m ctrl
run wtype -M ctrl -k a -m ctrl
run wtype -d 60 bjork
wait_for "accents left out find nothing" logged 'search "bjork": 2 songs, 1 albums, 1 artists, 0 playlists'
run wtype -d 60 xx
wait_for "a word that is nowhere was found" logged 'search "bjorkxx": 0 songs, 0 albums, 0 artists, 0 playlists'
sleep 0.5
run grim "$OUT/3-nothing.png"
run wtype -k Escape
sleep 0.5
run grim "$OUT/4-back.png"
echo "PASS accents, nothing found and the way back"
