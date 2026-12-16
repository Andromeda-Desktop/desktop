#!/usr/bin/env bash
# Build player_window_fixture explicitly. It scripts only the locality answer;
# no test command, environment switch or fake token is added to the shipped Player.
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/player-windows}
source "$(dirname "$0")/lib.sh"
PLAYER=$ROOT/apps/player/build/player_window_fixture
APP=dev.andromeda.Player
HOME_DIR=$RUNTIME/home
CLIP=$HOME_DIR/clip.mkv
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
  XDG_CONFIG_HOME="$HOME_DIR/.config" ANDROMEDA_LOG_LEVEL=debug)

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

windows() {
  local count
  count=$(run "$ANDROMEDA" windows --json | jq --arg app "$1" '[.. | objects | select(.app_id? == $app and .w > 0)] | length')
  [[ $count == "$2" ]]
}
open_files() {
  DBUS_SESSION_BUS_ADDRESS=$BUS gdbus call --session -d "$APP" -o /dev/andromeda/Player \
    -m org.freedesktop.Application.Open "$1" '{}' > /dev/null
}
original() { mpris Metadata | grep -Fq '/clip.mkv'; }
replacement() { mpris Metadata | grep -Fq '/second.mkv'; }
has_next() { mpris CanGoNext | grep -q 'true'; }
owner() {
  DBUS_SESSION_BUS_ADDRESS=$BUS gdbus call --session -d org.freedesktop.DBus \
    -o /org/freedesktop/DBus -m org.freedesktop.DBus.GetNameOwner org.mpris.MediaPlayer2.andromeda.Player
}
ln "$CLIP" "$HOME_DIR/queue.mkv"
ln "$CLIP" "$HOME_DIR/second.mkv"
start_player windows "$HOME_DIR/queue.mkv"
wait_for "first session has no queue" has_next
initial=$(owner)
open_files "['file://$HOME_DIR/second.mkv']"
wait_for "no late response" logged windows 'late response delivered'
open_files "['file://$HOME_DIR/second.mkv']"
wait_for "cancellation missing" logged windows 'resolve 2 hosts=1'
windows "$APP" 1 && playing && original && has_next || fail "late/cancelled decision affected original"
echo "PASS late and cancelled decisions"
open_files "['file://$HOME_DIR/missing.mkv', 'file://$HOME_DIR/second.mkv']"
wait_for "missing file not attempted" logged windows 'playback failed'
wait_for "failed candidate leaked a window" windows "$APP" 1
playing && original && has_next || fail "failed open replaced playback or queue"
echo "PASS first item failure preserves original playback"
before=$(position_s)
open_files "['file://$HOME_DIR/second.mkv']"
wait_for "not exactly two main windows" windows "$APP" 2
wait_for "MPRIS did not switch" replacement
wait_for "new clip not playing" playing
[[ $(owner) == "$initial" ]] && ! has_next || fail "MPRIS ownership or new queue incorrect"
run "$ANDROMEDA" windows --json > "$OUT/two-windows.json"
echo "PASS one new window and queue, original bus owner"
action view.pip
wait_for "PiP did not open" windows "$APP.PiP" 1
windows "$APP" 2 && playing && replacement || fail "PiP disrupted handoff"
action view.pip
wait_for "PiP did not close" windows "$APP.PiP" 0
echo "PASS single PiP roundtrip with two main windows"
action window.close
wait_for "second main did not close" windows "$APP" 1
wait_for "MPRIS did not return to the old session" original
wait_for "old session is not paused" paused
has_next && [[ $(owner) == "$initial" ]] && (( $(position_s) >= before )) || fail "queue, bus owner or playhead lost"
mpris_call org.mpris.MediaPlayer2.Player.Play
wait_for "first session cannot resume" playing
echo "PASS old session paused in place and resumable after peer close"
mpris_call org.mpris.MediaPlayer2.Quit
wait_for "last window leaked" unmapped
