#!/usr/bin/env bash
# Player P5: plays a generated clip, reports it over MPRIS, inhibits idle while video plays, and resumes after a
# restart (docs/apps.md §5). Fails when:
#   - the window does not map or MPRIS PlaybackStatus does not become Playing,
#   - a seek to 30 s does not show in MPRIS Position, or idle is not inhibited while playing / released on pause,
#   - relaunch does not resume the first file or drops the second file,
#   - a song opened again starts where it was left, or an hour of audio does not, or
#   - a bus denying the MPRIS name prevents local playback.
# Writes the app logs and state.json to $OUT (default ./artifacts/player-resume).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/player-resume}
source "$(dirname "$0")/lib.sh"
PLAYER=${PLAYER:-$ROOT/apps/player/build/andromeda-player}
APP=dev.andromeda.Player
HOME_DIR=$RUNTIME/home
CLIP=$HOME_DIR/clip.mkv
STATE=$HOME_DIR/.local/state/andromeda/$APP/state.json
boot_headless 1

fail() { echo "FAIL: $*"; exit 1; }
mkdir -p "$HOME_DIR"
ffmpeg -loglevel error -f lavfi -i testsrc=size=320x240:rate=25 -f lavfi -i sine=frequency=440 -t 60 \
  -c:v libx264 -preset ultrafast -c:a aac "$CLIP"

start_bus() {
  local bus_info
  bus_info=$(dbus-daemon --config-file="$1" --fork --print-address=1 --print-pid=1)
  BUS=$(sed -n 1p <<< "$bus_info")
  BUS_PID=$(sed -n 2p <<< "$bus_info")
}
start_bus "$ROOT/tests/e2e/private-bus.conf"
trap 'kill "$BUS_PID" 2> /dev/null || true; kill $(jobs -p) 2> /dev/null || true; wait 2> /dev/null; rm_runtime' EXIT
env_app=(env HOME="$HOME_DIR" XDG_STATE_HOME="$HOME_DIR/.local/state"
  XDG_CONFIG_HOME="$HOME_DIR/.config" ANDROMEDA_LOG_LEVEL=debug ANDROMEDA_PLAYER_MPV_OPTIONS=ao=null) # without a sound server a song waits

WAIT_S=5
win() { run "$ANDROMEDA" windows --json | jq -c "[.. | objects | select(.app_id? == \"$APP\")][0] // empty"; }
mapped() { local w; w=$(win); [[ -n $w && $(jq .w <<< "$w") -gt 0 ]]; }
unmapped() { [[ -z $(win) ]]; }
mpris() { # property
  DBUS_SESSION_BUS_ADDRESS=$BUS gdbus call --session -d org.mpris.MediaPlayer2.andromeda.Player \
    -o /org/mpris/MediaPlayer2 -m org.freedesktop.DBus.Properties.Get org.mpris.MediaPlayer2.Player "$1" 2> /dev/null
}
playing() { mpris PlaybackStatus | grep -q "'Playing'"; }
paused() { mpris PlaybackStatus | grep -q "'Paused'"; }
position_s() { mpris Position | grep -oE '[0-9]+' | tail -n 1 | awk '{print int($1 / 1000000)}'; }
position_between() { local p; p=$(position_s); [[ -n $p ]] && (( p >= $1 && p <= $2 )); }
logged() { grep -q "$2" "$OUT/$1.log"; }
start_player() { # name
  run "${env_app[@]}" DBUS_SESSION_BUS_ADDRESS="$BUS" "$PLAYER" "$CLIP" "${@:2}" > "$OUT/$1.log" 2>&1 &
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

start_player first
echo "PASS MPRIS Playing"
wait_for "idle was not inhibited while video plays" logged first "idle inhibited"
w=$(win)
# Wide movies use a centered 720-pixel capsule. Drag to 75% of its inset timeline.
x=$(jq '.x + (if .w >= 744 then (.w / 2 + 174 | floor) else (.w * 0.7 | floor) end)' <<< "$w")
y=$(jq '.y + .h - (if .w >= 744 then 76 else 28 end)' <<< "$w")
# The pointer fades the controls in. With software rendering on a busy machine their first frame can take over a second,
# and a press before it lands on the picture and pauses it.
# Keep the button down across a full playback tick: release seeks to the pointer, not to the old position.
run "$ROOT/compositor/build-debug/tests/pointer-client" 1280 720 move "$((x - 120))" "$y" pause 2500 press 272 \
  move "$x" "$y" pause 1400 release 272 > /dev/null
wait_for "held seek thumb did not land at the dragged position" position_between 41 54
echo "PASS drag across playback tick"
action seek "[<'30'>]"
wait_for "MPRIS Position did not reach 30 s after the seek" position_between 30 40
mpris_call org.mpris.MediaPlayer2.Player.Pause
wait_for "MPRIS did not report Paused" paused
wait_for "idle was not released on pause" logged first "idle released"
echo "PASS seek, idle inhibit and release"
paused_at=$(position_s)
mpris_call org.mpris.MediaPlayer2.Quit
wait_for "the player did not quit" unmapped
cp "$STATE" "$OUT/state.json" 2> /dev/null || fail "no state.json after quit"

ln "$CLIP" "$HOME_DIR/next track.mkv"
start_player second "$HOME_DIR/next track.mkv"
position_between "$((paused_at - 1))" "$((paused_at + 1))" \
  || fail "relaunch started at $(position_s) s, not near $paused_at s"
echo "PASS resume at ${paused_at} s"

has_next() { mpris CanGoNext | grep -q 'true'; }
second_file() { mpris Metadata | grep -Fq '/next%20track.mkv'; }
wait_for "second launch discarded the second file" has_next
mpris_call org.mpris.MediaPlayer2.Player.Next
wait_for "Next did not open the second file" second_file
echo "PASS multi-file open preserves order and decodes file URIs"

# A song starts from its beginning, a long recording goes on.
ffmpeg -loglevel error -f lavfi -i "sine=frequency=330:sample_rate=8000" -t 120 -c:a flac "$HOME_DIR/song.flac"
ffmpeg -loglevel error -f lavfi -i "sine=frequency=330:sample_rate=8000" -t 3600 -c:a flac "$HOME_DIR/talk.flac"
open_uri() {
  DBUS_SESSION_BUS_ADDRESS=$BUS gdbus call --session -d org.mpris.MediaPlayer2.andromeda.Player \
    -o /org/mpris/MediaPlayer2 -m org.mpris.MediaPlayer2.Player.OpenUri "file://$1" > /dev/null
}
shown() { mpris Metadata | grep -Fq "/$1'"; }
for name in song talk; do
  open_uri "$HOME_DIR/$name.flac"
  wait_for "$name.flac did not open" shown "$name.flac"
  wait_for "$name.flac did not play" position_between 0 5
  action seek "[<'60'>]"
  wait_for "$name.flac did not go to 60 s" position_between 60 70
done
open_uri "$HOME_DIR/song.flac"
wait_for "the song did not open again" shown song.flac
wait_for "the song went on at $(position_s) s, not from its start" position_between 0 10
open_uri "$HOME_DIR/talk.flac"
wait_for "the talk did not open again" shown talk.flac
wait_for "the talk did not go on where it was left" position_between 58 75
echo "PASS a song starts from its beginning, a long recording goes on"

mpris_call org.mpris.MediaPlayer2.Quit
wait_for "the player did not quit after Next" unmapped
kill "$BUS_PID"
sed '/<allow own="\*"\/>/a\    <deny own="org.mpris.MediaPlayer2.andromeda.Player"/>' \
  "$ROOT/tests/e2e/private-bus.conf" > "$RUNTIME/no-mpris.conf"
start_bus "$RUNTIME/no-mpris.conf"
run "${env_app[@]}" DBUS_SESSION_BUS_ADDRESS="$BUS" "$PLAYER" "$CLIP" > "$OUT/restricted.log" 2>&1 &
wait_for "MPRIS denial prevented the player window from opening" mapped
wait_for "MPRIS denial prevented playback" logged restricted "now playing"
if mpris PlaybackStatus; then fail "test bus did not deny MPRIS"; fi
echo "PASS local playback without MPRIS ownership"
