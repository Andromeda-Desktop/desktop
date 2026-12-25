#!/usr/bin/env bash
# Player, Up next: a video opened by itself brings the other videos of its folder, in the order Files shows them.
# Fails when:
#   - the folder does not join, or joining it disturbs the playing video,
#   - the Up next strip does not play the video picked with the keys,
#   - "10" does not come after "04", or
#   - the next video does not follow when one ends.
# Writes the app log and pictures of the strip to $OUT (default ./artifacts/player-up-next).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/player-up-next}
source "$(dirname "$0")/lib.sh"
PLAYER=${PLAYER:-$ROOT/apps/player/build/andromeda-player}
APP=dev.andromeda.Player
HOME_DIR=$RUNTIME/home
boot_headless 1

fail() { echo "FAIL: $*"; exit 1; }
FOLDER="$HOME_DIR/Autumn trip"
mkdir -p "$FOLDER"
# Ten seconds each, every one with a picture of its own.
n=0
for name in "01 Leaving the valley" "02 The long bridge" "03 Under the trees" "04 Red canyon" "10 Home again"; do
  n=$((n + 1))
  ffmpeg -loglevel error -f lavfi -i "gradients=size=640x360:rate=25:n=4:seed=$n:speed=0.02" \
    -f lavfi -i "sine=frequency=$((300 + n * 60))" -t 10 -c:v libx264 -preset ultrafast -c:a aac "$FOLDER/$name.mp4"
done

start_bus() {
  local bus_info
  bus_info=$(dbus-daemon --config-file="$1" --fork --print-address=1 --print-pid=1)
  BUS=$(sed -n 1p <<< "$bus_info")
  BUS_PID=$(sed -n 2p <<< "$bus_info")
}
start_bus "$ROOT/tests/e2e/private-bus.conf"
trap 'kill "$BUS_PID" 2> /dev/null || true; kill $(jobs -p) 2> /dev/null || true; wait 2> /dev/null; rm_runtime' EXIT
env_app=(env HOME="$HOME_DIR" XDG_STATE_HOME="$HOME_DIR/.local/state"
  XDG_CONFIG_HOME="$HOME_DIR/.config" ANDROMEDA_LOG_LEVEL=debug)

WAIT_S=5
win() { run "$ANDROMEDA" windows --json | jq -c "[.. | objects | select(.app_id? == \"$APP\")][0] // empty"; }
mapped() { local w; w=$(win); [[ -n $w && $(jq .w <<< "$w") -gt 0 ]]; }
mpris() { # property
  DBUS_SESSION_BUS_ADDRESS=$BUS gdbus call --session -d org.mpris.MediaPlayer2.andromeda.Player \
    -o /org/mpris/MediaPlayer2 -m org.freedesktop.DBus.Properties.Get org.mpris.MediaPlayer2.Player "$1" 2> /dev/null
}
playing() { mpris PlaybackStatus | grep -q "'Playing'"; }
paused() { mpris PlaybackStatus | grep -q "'Paused'"; }
logged() { grep -q "$2" "$OUT/$1.log"; }
start_player() { # name
  run "${env_app[@]}" DBUS_SESSION_BUS_ADDRESS="$BUS" "$PLAYER" "${@:2}" > "$OUT/$1.log" 2>&1 &
  wait_for "the player window did not map ($1)" mapped
  wait_for "MPRIS did not report Playing ($1)" playing
}
action() {
  DBUS_SESSION_BUS_ADDRESS=$BUS gdbus call --session -d "$APP" -o /dev/andromeda/Player \
    -m org.freedesktop.Application.ActivateAction "$1" "${2:-[]}" '{}' > /dev/null
}
mpris_call() {
  DBUS_SESSION_BUS_ADDRESS=$BUS gdbus call --session -d org.mpris.MediaPlayer2.andromeda.Player \
    -o /org/mpris/MediaPlayer2 -m "$1" > /dev/null
}

plays() { mpris Metadata | grep -Fq "$1"; } # a part of the file's address
has() { mpris "$1" | grep -q true; }
at_the_end() { ! has CanGoNext; }

start_player folder "$FOLDER/02 The long bridge.mp4"
wait_for "the folder's other videos did not join" logged folder "4 more videos in the folder"
wait_for "no next video" has CanGoNext
plays 02%20The%20long%20bridge || fail "joining the folder changed the playing video"
echo "PASS an opened video brings its folder"

action view.up-next
all_pictures() { [[ $(grep -ac "strip: 230400 bytes of picture, 10 s long" "$OUT/folder.log") -eq 5 ]]; }
WAIT_S=20
wait_for "the strip did not get a picture and a length for each video" all_pictures
WAIT_S=5
sleep 1
run grim "$OUT/1-up-next.png"
mpris_call org.mpris.MediaPlayer2.Player.Pause
wait_for "pause did not reach the player" paused
run wtype -k Right -k Right -k Return
wait_for "Enter on the fourth video did not play it" plays 04%20Red%20canyon
wait_for "a picked video did not start" playing
sleep 1
run grim "$OUT/2-picked.png"
run wtype -k Escape
echo "PASS the strip shows the folder and plays what is picked"

action view.up-next
sleep 2
# The strip stands over the controls, in the middle of the window; the fourth video is in the middle of it, the third before it.
W=$(win)
run "$ROOT/compositor/build-debug/tests/pointer-client" 1280 720 move "$(jq '.x + (.w / 2 | floor) - 80' <<< "$W")" \
  "$(jq '.y + .h - 177' <<< "$W")" pause 200 press 272 pause 60 release 272 > /dev/null
wait_for "a click on the picture before it did not play it" plays 03%20Under%20the%20trees
run wtype -k Escape
mpris_call org.mpris.MediaPlayer2.Player.Next
wait_for "Next did not go on to part 4" plays 04%20Red%20canyon
echo "PASS the pictures stand side by side and take a click"

mpris_call org.mpris.MediaPlayer2.Player.Next
wait_for "Part 10 did not follow part 4" plays 10%20Home%20again
wait_for "the last video still has a next one" at_the_end
echo "PASS the folder keeps the order Files shows"

WAIT_S=15
mpris_call org.mpris.MediaPlayer2.Player.Previous
wait_for "Previous did not go back" plays 04%20Red%20canyon
wait_for "the next video did not follow by itself" plays 10%20Home%20again
echo "PASS the next video follows at the end"
