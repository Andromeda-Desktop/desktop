#!/usr/bin/env bash
# Player: Play on the cover of an album.
# Fails when:
#   - it does not play the album in one press, on Home and on Albums, or leaves the page,
#   - a press beside it does not open the album,
#   - Shift+Return does not play the album with the keyboard on it.
# Writes player.log and the picture 1-home.png to $OUT (default ./artifacts/player-cover-play).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/player-cover-play}
source "$(dirname "$0")/lib.sh"
PLAYER=${PLAYER:-$ROOT/apps/player/build/andromeda-player}
APP=dev.andromeda.Player
HOME_DIR=$RUNTIME/home
MUSIC=$HOME_DIR/Music
boot_headless 1
fail() { echo "FAIL: $*"; exit 1; }

mkdir -p "$MUSIC" "$HOME_DIR/Videos" "$HOME_DIR/.config"
printf 'XDG_MUSIC_DIR="%s"\nXDG_VIDEOS_DIR="%s"\n' "$MUSIC" "$HOME_DIR/Videos" > "$HOME_DIR/.config/user-dirs.dirs"
for album in Blossom Harbour; do # Harbour comes last: first on Home, second on Albums
  mkdir -p "$MUSIC/$album"
  for n in 1 2; do
    ffmpeg -y -loglevel error -f lavfi -i "sine=frequency=$((200 + n * 40)):duration=60" -c:a flac -metadata title="$album $n" \
      -metadata artist="Mina Rai" -metadata album="$album" -metadata track=$n "$MUSIC/$album/0$n.flac"
  done
done

bus_info=$(dbus-daemon --config-file="$ROOT/tests/e2e/private-bus.conf" --fork --print-address=1 --print-pid=1)
BUS=$(sed -n 1p <<< "$bus_info")
BUS_PID=$(sed -n 2p <<< "$bus_info")
trap 'kill "$BUS_PID" 2> /dev/null || true; kill $(jobs -p) 2> /dev/null || true; wait 2> /dev/null; rm_runtime' EXIT
WAIT_S=10
MARK=0 # what the app logged since the last mark
clean_log() { sed 's/\x1b\[[0-9;]*m//g' "$OUT/player.log"; }
mark() { MARK=$(wc -l < "$OUT/player.log"); }
logged() { clean_log | tail -n "+$((MARK + 1))" | grep -qF "$1"; }
window() { run "$ANDROMEDA" windows --json | jq -c "[.. | objects | select(.app_id? == \"$1\")][0] // empty"; }
prop() {
  DBUS_SESSION_BUS_ADDRESS=$BUS gdbus call --session -d org.mpris.MediaPlayer2.andromeda.Player \
    -o /org/mpris/MediaPlayer2 -m org.freedesktop.DBus.Properties.Get org.mpris.MediaPlayer2.Player "$1" 2> /dev/null
}
status() { prop PlaybackStatus | grep -q "'$1'"; }
title() { prop Metadata | grep -qF "'xesam:title': <'$1'>"; }
# A click in the window, from the left and the top. The pointer rests first: Play comes with it.
click() {
  local w x y
  w=$(window "$APP")
  x=$(jq ".x + $1 | floor" <<< "$w")
  y=$(jq ".y + $2 | floor" <<< "$w")
  run "$ROOT/compositor/build-debug/tests/pointer-client" "${POINTER_SIZE[@]}" move "$x" "$y" pause 1000 press 272 pause 60 release 272 pause 100 > /dev/null
}
read -ra POINTER_SIZE <<< "$(run "$ANDROMEDA" outputs --json | jq -r '.. | objects | select(.logical? != null) | "\(.logical.w) \(.logical.h)"' 2> /dev/null | head -1)"
[[ ${#POINTER_SIZE[@]} == 2 ]] || POINTER_SIZE=(1280 720)

run env DBUS_SESSION_BUS_ADDRESS="$BUS" HOME="$HOME_DIR" XDG_CONFIG_HOME="$HOME_DIR/.config" \
  XDG_STATE_HOME="$HOME_DIR/.local/state" XDG_CACHE_HOME="$HOME_DIR/.cache" XDG_DATA_HOME="$HOME_DIR/.local/share" \
  ANDROMEDA_LOG_LEVEL=debug ANDROMEDA_PLAYER_MPV_OPTIONS="ao=null" "$PLAYER" > "$OUT/player.log" 2>&1 &
wait_for "the library is not listed" logged "library: 2 albums, 4 tracks"
sleep 1
click 354 199
wait_for "Play on Home does not play" title "Harbour 1"
wait_for "it does not play" status Playing
run grim "$OUT/1-home.png"
click 480 199 # the second album
wait_for "Play left Home, or the second album does not play" title "Blossom 1"
echo "PASS one press on Home"

click 60 112 # Albums
sleep 0.5
run "$ROOT/compositor/build-debug/tests/pointer-client" "${POINTER_SIZE[@]}" move 640 160 pause 600 > /dev/null
run grim "$OUT/2-albums.png"
click 566 235 # Harbour
wait_for "Play on Albums does not play" title "Harbour 1"
run wtype -k Left # from the album pressed last
run wtype -M shift -k Return -m shift
wait_for "Shift+Return does not play" title "Blossom 1"
echo "PASS one press on Albums, and the keyboard"

click 330 169 # the middle of the cover
sleep 0.7
title "Blossom 1" || fail "a press on the cover played the album"
click 350 315 # the second song of the album's page
wait_for "a press on the cover does not open the album" title "Blossom 2"
echo "PASS the cover opens the album"
