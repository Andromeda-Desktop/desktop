#!/usr/bin/env bash
# Player: the small window for music.
# Fails when:
#   - P does not open it over the other windows, or its buttons do not work,
#   - the words open anywhere but in its corner, or do not follow the song,
#   - the music stops when the main window closes, or "Return to Player" does not bring the main window back,
#   - closing it does not pause, a video leaves it open, or it forgets the size it had.
# Writes player.log and the pictures 1-short.png and 2-words.png to $OUT (default ./artifacts/player-small-window).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/player-small-window}
source "$(dirname "$0")/lib.sh"
PLAYER=${PLAYER:-$ROOT/apps/player/build/andromeda-player}
APP=dev.andromeda.Player
HOME_DIR=$RUNTIME/home
MUSIC=$HOME_DIR/Music
boot_headless 1
fail() { echo "FAIL: $*"; exit 1; }

mkdir -p "$MUSIC/Album" "$HOME_DIR/Videos" "$HOME_DIR/.config"
printf 'XDG_MUSIC_DIR="%s"\nXDG_VIDEOS_DIR="%s"\n' "$MUSIC" "$HOME_DIR/Videos" > "$HOME_DIR/.config/user-dirs.dirs"
n=0
for title in "Slow river" "Paper boats" "Third stall"; do
  n=$((n + 1))
  ffmpeg -y -loglevel error -f lavfi -i "sine=frequency=$((200 + n * 40)):duration=90" -c:a flac -metadata title="$title" \
    -metadata artist="Mina Rai" -metadata album="Blossom" -metadata track=$n "$MUSIC/Album/0$n.flac"
done
printf '[00:05.00]The kettle hums\n[00:20.00]A paper boat\n[00:35.00]नदी बिस्तारै बग्छ\n[00:50.00]The water knows\n' > "$MUSIC/Album/01.lrc"
ffmpeg -y -loglevel error -f lavfi -i "testsrc2=s=640x360:r=10:d=60" -c:v libx264 -preset ultrafast "$HOME_DIR/Videos/Ferry.mkv"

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
small() { window "$APP.PiP"; }
open_now() { [[ -n $(window "$1") ]]; }
gone() { [[ -z $(window "$1") ]]; }
is() { [[ $(small | jq -c "$1") == "$2" ]]; }
prop() {
  DBUS_SESSION_BUS_ADDRESS=$BUS gdbus call --session -d org.mpris.MediaPlayer2.andromeda.Player \
    -o /org/mpris/MediaPlayer2 -m org.freedesktop.DBus.Properties.Get org.mpris.MediaPlayer2.Player "$1" 2> /dev/null
}
status() { prop PlaybackStatus | grep -q "'$1'"; }
title() { prop Metadata | grep -qF "'xesam:title': <'$1'>"; }
position() { prop Position | grep -oE '[0-9]+' | tail -n 1; }
between() { local at; at=$(position); (( ${at:-0} >= $1 * 1000000 && ${at:-0} < $2 * 1000000 )); }
action() {
  DBUS_SESSION_BUS_ADDRESS=$BUS gdbus call --session -d "$APP" -o /dev/andromeda/Player \
    -m org.freedesktop.Application.ActivateAction "$1" "${2:-[]}" '{}' > /dev/null
}
# A click in the small window, from the left or with a minus from the right; the same from the top. The pointer rests
# first: some buttons come with it.
click() {
  local w x y
  w=$(small)
  x=$(jq "if $1 < 0 then .x + .w + ($1) else .x + $1 end | floor" <<< "$w")
  y=$(jq "if $2 < 0 then .y + .h + ($2) else .y + $2 end | floor" <<< "$w")
  run "$ROOT/compositor/build-debug/tests/pointer-client" "${POINTER_SIZE[@]}" move "$x" "$y" pause 1000 press 272 pause 60 release 272 pause 100 > /dev/null
}
read -ra POINTER_SIZE <<< "$(run "$ANDROMEDA" outputs --json | jq -r '.. | objects | select(.logical? != null) | "\(.logical.w) \(.logical.h)"' 2> /dev/null | head -1)"
[[ ${#POINTER_SIZE[@]} == 2 ]] || POINTER_SIZE=(1280 720)

run env DBUS_SESSION_BUS_ADDRESS="$BUS" HOME="$HOME_DIR" XDG_CONFIG_HOME="$HOME_DIR/.config" \
  XDG_STATE_HOME="$HOME_DIR/.local/state" XDG_CACHE_HOME="$HOME_DIR/.cache" XDG_DATA_HOME="$HOME_DIR/.local/share" \
  ANDROMEDA_LOG_LEVEL=debug ANDROMEDA_PLAYER_MPV_OPTIONS="ao=null" "$PLAYER" > "$OUT/player.log" 2>&1 &
wait_for "the library is not listed" logged "library: 1 albums, 3 tracks"
action library.play-album "[<'Blossom'>]"
wait_for "the album does not play" title "Slow river"
wait_for "the player has no window" open_now "$APP"
sleep 0.5
run wtype -k p
wait_for "P does not open the small window" open_now "$APP.PiP"
wait_for "the small window is not on top, or has another size" is '[.pinned,.floating,.w,.h]' '[true,true,360,104]'
open_now "$APP" || fail "the main window left"
sleep 1
run grim "$OUT/1-short.png"
corner=$(small | jq -c '[.x + .w, .y + .h]')
click 195 73
wait_for "Next does not work" title "Paper boats"
click 115 73
wait_for "Previous does not work" title "Slow river"
click 155 73
wait_for "Pause does not work" status Paused
click 155 73
wait_for "Play does not work" status Playing
click 285 73
wait_for "a press on the line does not go there" between 40 52
click 285 73
echo "PASS on top, with its controls"

mark
click -68 20 # Show Lyrics
wait_for "the words do not open" is '[.w,.h]' '[360,250]'
[[ $(small | jq -c '[.x + .w, .y + .h]') == "$corner" ]] || fail "the small window left its corner"
wait_for "the words do not show" logged "lyrics: words, 4 lines"
action seek "[<'20'>]"
wait_for "the words do not follow the song" logged "lyrics: at 2"
run "$ROOT/compositor/build-debug/tests/pointer-client" "${POINTER_SIZE[@]}" move 5 5 pause 100 > /dev/null
sleep 1.5
run grim "$OUT/2-words.png"
click -84 -26 # Hide Lyrics
wait_for "the words do not close" is '[.w,.h]' '[360,104]'
[[ $(small | jq -c '[.x + .w, .y + .h]') == "$corner" ]] || fail "the small window did not go back to its corner"
run wtype -k l
wait_for "L does not open the words" is '[.w,.h]' '[360,250]'
echo "PASS the words, in the same corner"

run "$ANDROMEDA" msg "window-close:$(window "$APP" | jq -r .id)" > /dev/null
wait_for "the main window does not close" gone "$APP"
status Playing || fail "the music stopped with the main window"
click -52 -26 # Return to Player
wait_for "the main window does not come back" open_now "$APP"
wait_for "the small window stays" gone "$APP.PiP"
status Playing || fail "the music stopped on the way back"
echo "PASS the music goes on without the main window, and back"

action view.pip
wait_for "the small window does not open again" open_now "$APP.PiP"
wait_for "it forgot its size" is '[.w,.h]' '[360,250]'
sleep 0.5
click -24 -26 # Pause and Close
wait_for "it does not close" gone "$APP.PiP"
wait_for "the music goes on after Close" status Paused
open_now "$APP" || fail "the main window left with it"
action view.pip
wait_for "the small window does not open for the video test" open_now "$APP.PiP"
DBUS_SESSION_BUS_ADDRESS=$BUS gdbus call --session -d "$APP" -o /dev/andromeda/Player \
  -m org.freedesktop.Application.Open "['file://$HOME_DIR/Videos/Ferry.mkv']" '{}' > /dev/null
wait_for "a video leaves the small window for music open" gone "$APP.PiP"
open_now "$APP" || fail "no window for the video"
echo "PASS closed by hand it pauses, and a video takes the main window"
