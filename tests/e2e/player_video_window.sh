#!/usr/bin/env bash
# Player: the window of a video.
# Fails when:
#   - a floating window does not take the shape of its video, wide or tall, inside the size the user gave it,
#   - Back over the video does not lead to the library, or the window does not get its size back, also after full screen,
#   - a click on Back pauses the video, where the pointer came to it while the controls were going away,
#   - the size of the video is remembered in place of the user's,
#   - a drag on the video does not move the window, or pauses it,
#   - a click on the video does not pause, or a double click does not go full screen,
#   - a size the user gives the window while the video plays does not stay, or the next video finds no shape in it,
#   - the close button over the video does not close the window.
# Writes the log to $OUT (default ./artifacts/player-video-window).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/player-video-window}
source "$(dirname "$0")/lib.sh"
PLAYER=${PLAYER:-$ROOT/apps/player/build/andromeda-player}
APP=dev.andromeda.Player
HOME_DIR=$RUNTIME/home
VIDEOS=$HOME_DIR/Videos
STATE=$HOME_DIR/.local/state/andromeda/$APP
boot_headless 1
cat >> "$RUNTIME/andromeda.toml" <<'CONFIG'
[[window_rule]]
match.app_id = "^dev.andromeda.Player$"
default_floating = true
default_position = { x = 40, y = 30, anchor = "top_left" }
CONFIG
run "$ANDROMEDA" msg config-reload > /dev/null
fail() { echo "FAIL: $*"; exit 1; }

mkdir -p "$VIDEOS" "$HOME_DIR/.config" "$STATE"
printf 'XDG_VIDEOS_DIR="%s"\n' "$VIDEOS" > "$HOME_DIR/.config/user-dirs.dirs"
echo '{"window":{"main":{"width":900,"height":600}}}' > "$STATE/state.json"
ffmpeg -y -loglevel error -f lavfi -i "testsrc2=s=320x180:r=10:d=200" -c:v libx264 -preset ultrafast -g 10 "$VIDEOS/Wide.mp4"
ffmpeg -y -loglevel error -f lavfi -i "testsrc2=s=180x240:r=10:d=200" -c:v libx264 -preset ultrafast -g 10 "$VIDEOS/Tall.mp4"

bus_info=$(dbus-daemon --config-file="$ROOT/tests/e2e/private-bus.conf" --fork --print-address=1 --print-pid=1)
BUS=$(sed -n 1p <<< "$bus_info")
BUS_PID=$(sed -n 2p <<< "$bus_info")
trap 'kill "$BUS_PID" 2> /dev/null || true; kill $(jobs -p) 2> /dev/null || true; wait 2> /dev/null; rm_runtime' EXIT
WAIT_S=10
LOG=$OUT/player.log
# What the app logged since the last mark.
MARK=0
clean_log() { sed 's/\x1b\[[0-9;]*m//g' "$LOG"; }
mark() { MARK=$(wc -l < "$LOG"); }
logged() { clean_log | tail -n "+$((MARK + 1))" | grep -qF "$1"; }
win() { run "$ANDROMEDA" windows --json | jq -c "[.. | objects | select(.app_id? == \"$APP\")][0] // empty"; }
unmapped() { [[ -z $(win) ]]; }
prop() {
  DBUS_SESSION_BUS_ADDRESS=$BUS gdbus call --session -d org.mpris.MediaPlayer2.andromeda.Player \
    -o /org/mpris/MediaPlayer2 -m "org.freedesktop.DBus.Properties.$1" org.mpris.MediaPlayer2.Player "${@:2}" 2> /dev/null
}
status() { prop Get PlaybackStatus | grep -q "'$1'"; }
player() {
  DBUS_SESSION_BUS_ADDRESS=$BUS gdbus call --session -d org.mpris.MediaPlayer2.andromeda.Player \
    -o /org/mpris/MediaPlayer2 -m "org.mpris.MediaPlayer2.$1" "${@:2}" > /dev/null
}
action() {
  DBUS_SESSION_BUS_ADDRESS=$BUS gdbus call --session -d "$APP" -o /dev/andromeda/Player \
    -m org.freedesktop.Application.ActivateAction "$1" "${2:-[]}" '{}' > /dev/null
}
open_file() {
  DBUS_SESSION_BUS_ADDRESS=$BUS gdbus call --session -d "$APP" -o /dev/andromeda/Player \
    -m org.freedesktop.Application.Open "['file://$(sed 's/ /%20/g' <<< "$1")']" '{}' > /dev/null
}
start_player() {
  MARK=0
  run env DBUS_SESSION_BUS_ADDRESS="$BUS" HOME="$HOME_DIR" XDG_CONFIG_HOME="$HOME_DIR/.config" \
    XDG_STATE_HOME="$HOME_DIR/.local/state" XDG_CACHE_HOME="$HOME_DIR/.cache" XDG_DATA_HOME="$HOME_DIR/.local/share" \
    ANDROMEDA_LOG_LEVEL=debug ANDROMEDA_PLAYER_MPV_OPTIONS="ao=null" "$PLAYER" > "$LOG" 2>&1 &
  wait_for "the libraries are not listed" listed "$1"
}
listed() { logged "$1 videos in"; }
stop_player() {
  player Quit
  wait_for "the player did not quit" unmapped
}
back() { run wtype -M alt -k Left -m alt; }
# Clicks at a place in the window: from the left, or from the right with a minus; from the top.
click() { # x y [button]
  local w x y b=${3:-272}
  w=$(win)
  x=$(jq "if $1 < 0 then .x + .w + ($1) else .x + $1 end | floor" <<< "$w")
  y=$(jq ".y + $2 | floor" <<< "$w")
  run "$ROOT/compositor/build-debug/tests/pointer-client" "${POINTER_SIZE[@]}" move "$x" "$y" pause 150 press "$b" pause 60 release "$b" pause 100 > /dev/null
}
read -ra POINTER_SIZE <<< "$(run "$ANDROMEDA" outputs --json | jq -r '.. | objects | select(.logical? != null) | "\(.logical.w) \(.logical.h)"' 2> /dev/null | head -1)"
[[ ${#POINTER_SIZE[@]} == 2 ]] || POINTER_SIZE=(1280 720)
size() { # width height, a pixel more or less
  local now
  now=$(win)
  jq -e "((.w - $1) | fabs) <= 1 and ((.h - $2) | fabs) <= 1" <<< "$now" > /dev/null
}
full() { jq -e .fullscreen <<< "$(win)" > /dev/null; }
framed() { ! full; }
saved() { jq -e ".window.main | .width == $1 and .height == $2" "$STATE/state.json" > /dev/null; }
pointer() { run "$ROOT/compositor/build-debug/tests/pointer-client" "${POINTER_SIZE[@]}" "$@" > /dev/null; }

start_player 2
wait_for "the library has not its size" size 900 600
open_file "$VIDEOS/Wide.mp4"
wait_for "the video does not play" status Playing
wait_for "the window has not the shape of a wide video" size 900 506
open_file "$VIDEOS/Tall.mp4"
wait_for "the window has not the shape of a tall video" size 450 600
sleep 1.5 # past the opening
saved 900 600 || fail "the size of a video was remembered"
echo "PASS the window takes the shape of its video"

click 60 30 # the name, with Back
wait_for "Back over the video does not lead to the library" status Stopped
wait_for "the window did not get its size back" size 900 600
echo "PASS Back over the video"

open_file "$VIDEOS/Wide.mp4"
wait_for "the video does not play for Back" status Playing
wait_for "the window has not the shape for Back" size 900 506
sleep 1
at=$(win)
x=$(jq '.x | floor' <<< "$at") y=$(jq '.y | floor' <<< "$at")
# The controls go 2.2 s after the last motion, in some tenths of a second; the pointer comes from outside right onto Back.
pointer move $((x + 450)) $((y + 250)) pause 100 move $((x + 1000)) $((y + 600)) pause 2000 move $((x + 60)) $((y + 30)) pause 600 press 272 pause 60 release 272 pause 100
wait_for "a click on Back while the controls were going does not lead to the library" status Stopped
wait_for "the window did not get its size back a second time" size 900 600
echo "PASS Back while the controls go"

open_file "$VIDEOS/Wide.mp4"
wait_for "the video does not play again" status Playing
wait_for "the window did not take the shape again" size 900 506
sleep 1.5
click 450 250
wait_for "a click does not pause" status Paused
player Player.Play
wait_for "it does not go on" status Playing
sleep 0.6
before=$(jq .x <<< "$(win)")
pointer move 400 300 pause 150 press 272 pause 250 move 420 300 pause 250 move 480 320 pause 250 move 520 330 pause 250 release 272 pause 100
moved() { (( $(jq '.x | floor' <<< "$(win)") >= ${before%.*} + 60 )); }
wait_for "a drag does not move the window" moved
status Playing || fail "a drag paused the video"
size 900 506 || fail "a drag changed the size"
echo "PASS click and drag"

# The clock of the pointer starts anew with each call: a second later no click of an earlier one counts.
pointer move 500 300 pause 1000 press 272 pause 40 release 272 pause 80 press 272 pause 40 release 272 pause 100
wait_for "a double click does not go full screen" full
status Playing || fail "a double click paused the video"
back
wait_for "Back does not leave the video" status Stopped
run wtype -k Escape
wait_for "the window stays full" framed
wait_for "the size did not come back after full screen" size 900 600
echo "PASS full screen"

open_file "$VIDEOS/Wide.mp4"
wait_for "the window did not take the shape a third time" size 900 506
sleep 1.5
w=$(win)
x=$(jq ".x + .w + 3 | floor" <<< "$w") y=$(jq ".y + 200 | floor" <<< "$w") # the edge is just outside
pointer move "$x" "$y" pause 150 press 272 pause 250 move $((x - 40)) "$y" pause 250 move $((x - 200)) "$y" pause 250 release 272 pause 100
wait_for "the window has not the size it was given" size 700 506
open_file "$VIDEOS/Tall.mp4"
sleep 1.5
size 700 506 || fail "a video took the size the user gave"
back
wait_for "Back does not leave the last video" status Stopped
sleep 1
size 700 506 || fail "the library took back a size the user changed"
open_file "$VIDEOS/Wide.mp4"
wait_for "a video does not take its shape in a size the user gave" size 700 394
back
wait_for "the size of the user's does not come back" size 700 506
echo "PASS a size of the user's stays"

open_file "$VIDEOS/Wide.mp4"
wait_for "the last video does not play" status Playing
sleep 1.5
click -34 30
wait_for "the close button does not close" unmapped
echo "PASS the buttons of the window"
