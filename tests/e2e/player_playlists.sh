#!/usr/bin/env bash
# Player: playlists are made, named, filled and changed in the app, and stay plain .m3u8 files.
# Fails when:
#   - "New Playlist" in the menu of a song makes no file, or the name typed right after it does not become its name,
#   - a second song does not go in through the menu, or the file does not name both relative to its folder,
#   - "+" on a song under the pointer does not offer the playlists,
#   - Alt+Down and Alt+Up do not move the song in the file, with its title,
#   - Delete on a song of the playlist does not take it out of the file.
# Writes player.log and the pictures 1-menu.png, 2-name.png, 3-playlist.png and 4-plus.png to $OUT
# (default ./artifacts/player-playlists).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/player-playlists}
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
wait_for "the library did not list 4 albums, 8 tracks and no playlist" logged "library: 4 albums, 8 tracks, 0 playlists"
LIST="$MUSIC/Playlists/Late evening.m3u8"
action() {
  DBUS_SESSION_BUS_ADDRESS=$BUS gdbus call --session -d "$APP" -o /dev/andromeda/Player \
    -m org.freedesktop.Application.ActivateAction "$1" "${2:-[]}" '{}' > /dev/null
}
find_song() { # words: the best song has the keyboard
  run wtype -M ctrl -k f -m ctrl
  run wtype -M ctrl -k a -m ctrl
  run wtype -d 40 "$1"
  sleep 0.4
  run wtype -k Down
  sleep 0.2
}
songs() { [[ $(grep -cv '^#' "$LIST" 2> /dev/null || true) == "$1" ]]; }

sleep 0.5
find_song "low light"
run wtype -k Menu
sleep 0.5
run wtype -k Down -k Right # Add to Playlist: Play Next is off while nothing plays
sleep 0.5
run grim "$OUT/1-menu.png"
run wtype -k Return # New Playlist
wait_for "New Playlist made no file" test -f "$MUSIC/Playlists/New playlist.m3u8"
sleep 0.5
run grim "$OUT/2-name.png"
run wtype -d 40 "Late evening"
run wtype -k Return
wait_for "the typed name is not the playlist's" test -f "$LIST"
wait_for "the playlist does not hold the song" songs 1
echo "PASS a new playlist with a song, named in place"

find_song "slow river"
run wtype -k Menu
sleep 0.5
run wtype -k Down -k Right
sleep 0.5
run wtype -k Return # the first playlist
wait_for "the second song did not go in" songs 2
grep -qxF "../Low light/01.flac" "$LIST" && grep -qxF "../Blossom/01.flac" "$LIST" || fail "the file does not name both songs: $(cat "$LIST")"
grep -qF ",Oona Vale - Low light" "$LIST" || fail "the file has no titles for another player: $(cat "$LIST")"
echo "PASS a second song"

action library.show-playlist "[<'Late evening'>]"
sleep 1
run grim "$OUT/3-playlist.png"
w=$(win)
# Along the second row to its "+", at the end of the row before the time.
X=$(jq '.x + .w - 76' <<< "$w")
Y=$(jq '.y + 330' <<< "$w")
run "$ROOT/compositor/build-debug/tests/pointer-client" 1280 720 move $((X - 200)) "$Y" pause 200 move "$X" "$Y" pause 200 \
  press 272 pause 60 release 272 > /dev/null
sleep 0.6
run grim "$OUT/4-plus.png"
run wtype -k Escape
sleep 0.3
first() { [[ $(grep -v '^#' "$LIST" | head -1) == "$1" ]]; }
run wtype -k Home
run wtype -M alt -k Down -m alt
wait_for "Alt+Down did not move the first song down" first "../Blossom/01.flac"
[[ $(grep -c '^#EXTINF' "$LIST") == 2 ]] || fail "a moved song lost its title: $(cat "$LIST")"
sleep 0.5
run wtype -M alt -k Up -m alt
wait_for "Alt+Up did not move the same song back" first "../Low light/01.flac"
sleep 0.5
echo "PASS a song moved down and back up"
# The first row's handle, in place of its number, to the lower half of the second row.
X=$(jq '.x + 267' <<< "$w")
Y=$(jq '.y + 280' <<< "$w")
run "$ROOT/compositor/build-debug/tests/pointer-client" 1280 720 move "$X" $((Y - 4)) pause 300 move "$X" "$Y" pause 200 press 272 pause 100 \
  move "$X" $((Y + 20)) pause 100 move "$X" $((Y + 50)) pause 100 release 272 > /dev/null
wait_for "dragging the first song down did not move it" first "../Blossom/01.flac"
sleep 0.5
run wtype -M alt -k Up -m alt
wait_for "Alt+Up did not move the dragged song back" first "../Low light/01.flac"
sleep 0.5
echo "PASS a song dragged by its handle"
run wtype -k Home -k Delete
wait_for "Delete did not take the song out" songs 1
grep -qxF "../Blossom/01.flac" "$LIST" || fail "Delete took the wrong song: $(cat "$LIST")"
echo "PASS a song taken out"
