#!/usr/bin/env bash
# Build player_window_fixture explicitly. It scripts only the locality answer;
# no test command, environment switch or fake token is added to the shipped Player.
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/player-windows}
source "$(dirname "$0")/lib.sh"
PLAYER=${PLAYER_WINDOW_FIXTURE:-$ROOT/apps/player/build/player_window_fixture}
if [[ ! -x $PLAYER && -z ${PLAYER_WINDOW_FIXTURE:-} ]]; then
  [[ -f $ROOT/apps/player/build/build.ninja ]] || { echo "SKIP: apps/player/build is not set up (just build player)"; exit 77; }
  "$ROOT/tools/build.sh" meson compile -C "$ROOT/apps/player/build" player_window_fixture > "$RUNTIME/fixture-build.log" 2>&1 ||
    { tail -n 20 "$RUNTIME/fixture-build.log" >&2; echo "FAIL: player_window_fixture did not build" >&2; exit 1; }
fi
[[ -x $PLAYER ]] || { echo "FAIL: PLAYER_WINDOW_FIXTURE=$PLAYER is not executable" >&2; exit 1; }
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
  XDG_CONFIG_HOME="$HOME_DIR/.config" ANDROMEDA_LOG_LEVEL=debug
  ANDROMEDA_PLAYER_MPV_OPTIONS="${ANDROMEDA_PLAYER_MPV_OPTIONS:-ao=null}")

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
run "${env_app[@]}" DBUS_SESSION_BUS_ADDRESS="$BUS" "$PLAYER" > "$OUT/windows.log" 2>&1 &
wait_for "pristine main did not open" mapped
initial=$(owner)
open_files "['file://$HOME_DIR/second.mkv']"
open_files "['file://$HOME_DIR/second.mkv']"
wait_for "invalid decision not checked" logged windows 'resolve 2 hosts=1'
windows "$APP" 1 && ! logged windows 'play .*/second.mkv' || fail "invalid slot replaced or created a window"
open_files "['file://$HOME_DIR/second.mkv']"
wait_for "local confirmation not requested" logged windows 'local confirmation declined'
windows "$APP" 1 && ! logged windows 'play .*/second.mkv' || fail "stale local confirmation changed playback"
echo "PASS denied local confirmation, including late duplicate"
open_files "['file://$CLIP', 'file://$HOME_DIR/queue.mkv']"
wait_for "exact main did not receive first clip" original
wait_for "first session has no queue" has_next
wait_for "first session did not play" playing
open_files "['file://$HOME_DIR/second.mkv']"
wait_for "busy main not checked" logged windows 'resolve 5 hosts=1'
windows "$APP" 1 && original && has_next && ! logged windows 'play .*/second.mkv' || fail "busy main was replaced"
echo "PASS exact pristine local main; missing, invalid and busy slots decline"
open_files "['file://$HOME_DIR/second.mkv']"
# Cold PiP may map slowly. Keep it open until the stale reply and prove
# that the original queue and timeline survive while both hosts are live.
wait_for "missing cold roster check" logged windows 'resolve 6 hosts=1'
action view.pip
wait_for "cold PiP did not open" windows "$APP.PiP" 1
wait_for "no response while in PiP" logged windows 'pre-PiP response 6 delivered'
awk '
  /^resolve 6 hosts=1$/ { pending=1; next }
  pending && /video moved to a new window/ { moves++ }
  pending && /^pre-PiP reply hosts=2 ms=[0-9]+$/ {
    sub(/^ms=/, "", $4)
    if (moves == 1 && $4 + 0 < 2000) ok=1
    pending=0
  }
  END { exit !ok }
' "$OUT/windows.log" || fail "cold reply did not arrive during PiP before timeout"
progresses() { local p; p=$(position_s); [[ -n $p ]] && (( p > held_position )); }
held_position=$(position_s)
wait_for "stale reply stalled PiP" progresses
windows "$APP" 1 && windows "$APP.PiP" 1 && playing && original && has_next &&
  ! logged windows 'play .*/second.mkv' || fail "stale reply affected cold PiP"
action view.pip
wait_for "cold PiP did not close" windows "$APP.PiP" 0
held_position=$(position_s)
wait_for "original did not resume after PiP" progresses
echo "PASS cold stale reply ignored with both hosts; original advances in PiP and main"

open_files "['file://$HOME_DIR/second.mkv']"
wait_for "missing pending roster check" logged windows 'resolve 7 hosts=1'
action view.pip
wait_for "pending PiP did not open" windows "$APP.PiP" 1
action view.pip
wait_for "pending PiP did not close" windows "$APP.PiP" 0
wait_for "no response after PiP roundtrip" logged windows 'pre-PiP response 7 delivered'
# Both transfers and removal of the PiP host must precede the callback, and
# the callback must precede the 2s timeout or this would only test expiration.
awk '
  /^resolve 7 hosts=1$/ { pending=1; next }
  pending && /video moved to a new window/ { moves++ }
  pending && /^pre-PiP reply hosts=1 ms=[0-9]+$/ {
    sub(/^ms=/, "", $4)
    if (moves == 2 && $4 + 0 < 2000) ok=1
    pending=0
  }
  END { exit !ok }
' "$OUT/windows.log" || fail "roster replay did not return to main before an on-time reply"
held_position=$(position_s)
wait_for "stale reply stalled restored main" progresses
windows "$APP" 1 && playing && original && has_next && ! logged windows 'play .*/second.mkv' || fail "stale roster accepted"
echo "PASS stale decision ignored after main to PiP to main"
open_files "['file://$HOME_DIR/second.mkv']"
wait_for "no late response" logged windows 'late response delivered'
open_files "['file://$HOME_DIR/second.mkv']"
wait_for "cancellation missing" logged windows 'resolve 9 hosts=1'
windows "$APP" 1 && playing && original && has_next || fail "late/cancelled decision affected original"
echo "PASS late and cancelled decisions"
mkfifo "$HOME_DIR/stream.mkv"
open_files "['file://$HOME_DIR/stream.mkv']"
wait_for "unsupported stream did not decline" logged windows 'discarding unavailable or stale document batch'
windows "$APP" 1 && playing && original && has_next || fail "unsupported stream disrupted original"
echo "PASS nonregular input declined without loading"
printf 'not a movie' > "$HOME_DIR/broken.mkv"
open_files "['file://$HOME_DIR/broken.mkv', 'file://$HOME_DIR/second.mkv']"
wait_for "broken file not attempted" logged windows 'playback failed'
wait_for "failed candidate leaked a window" windows "$APP" 1
playing && original && has_next || fail "failed open replaced playback or queue"
echo "PASS first item failure preserves original playback"
# Hold the asynchronous decision, not I/O or the renderer. A fully prepared
# candidate must not even enter DeskApp's window list or the compositor layout.
ln "$CLIP" "$HOME_DIR/legacy.mkv"
legacy() { mpris Metadata | grep -Fq '/legacy.mkv'; }
ln "$CLIP" "$HOME_DIR/pending.mkv"
ln "$CLIP" "$HOME_DIR/vanished.mkv"
old_host=$(win | jq -r .id)
old_active() {
  run "$ANDROMEDA" windows --json | jq -e --arg app "$APP" --arg old "$old_host" \
    'any(.[]; .app_id == $app and .id == $old and .active)' > /dev/null
}
open_files "['file://$HOME_DIR/pending.mkv']"
wait_for "candidate did not reach hidden confirmation" logged windows 'candidate ready but hidden; windows=1'
held_position=$(position_s)
wait_for "original did not play through held confirmation" progresses
windows "$APP" 1 && old_active && original && playing && has_next ||
  fail "preparation mapped a host, took focus or disrupted the original queue"
open_files "['file://$HOME_DIR/legacy.mkv', 'file://$HOME_DIR/queue.mkv']"
wait_for "wrong host active on legacy re-entry" logged windows 'committed host is the only window before ordinary Open'
wait_for "ordinary Open lost during pending cancellation" legacy
wait_for "ordinary queue lost" has_next
wait_for "ordinary open stopped playback" playing
windows "$APP" 1 && old_active || fail "superseded candidate subsequently mapped"
echo "PASS hidden preparation, supersession and late approval left one original host"
open_files "['file://$HOME_DIR/vanished.mkv']"
wait_for "second candidate did not reach hidden confirmation" logged windows 'second candidate ready but hidden; windows=1'
action view.pip
wait_for "PiP did not map while a candidate was hidden" windows "$APP.PiP" 1
wait_for "late approval was not delivered during PiP" logged windows 'second approval after host change; windows=2'
held_position=$(position_s)
wait_for "old video did not advance after stale approval" progresses
windows "$APP" 1 && windows "$APP.PiP" 1 && legacy && playing && has_next ||
  fail "invalidated candidate affected the PiP session or mapped"
action view.pip
wait_for "PiP did not close after invalidated candidate" windows "$APP.PiP" 0
echo "PASS exact host change invalidates an already decoded candidate"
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
wait_for "MPRIS did not return to the old session" legacy
wait_for "old session is not paused" paused
has_next && [[ $(owner) == "$initial" ]] && (( $(position_s) >= before )) || fail "queue, bus owner or playhead lost"
mpris_call org.mpris.MediaPlayer2.Player.Play
wait_for "first session cannot resume" playing
echo "PASS old session paused in place and resumable after peer close"
# Track identity must also change when two sessions play the identical URI.
track_id() { mpris Metadata | grep -oE '/dev/andromeda/Player/track/[0-9]+' | head -1; }
old_id=$(track_id)
different_track() { local id; id=$(track_id); [[ -n $id && $id != "$old_id" ]]; }
open_files "['file://$HOME_DIR/legacy.mkv']"
wait_for "same path did not open a new session" windows "$APP" 2
wait_for "same-path rebind reused the old ID" different_track
wait_for "same-path target not playing" playing
legacy && ! has_next || fail "same path did not select the new queue"
DBUS_SESSION_BUS_ADDRESS=$BUS gdbus call --session -d org.mpris.MediaPlayer2.andromeda.Player \
  -o /org/mpris/MediaPlayer2 -m org.mpris.MediaPlayer2.Player.SetPosition "$old_id" 45000000 > /dev/null
grew() { local p; p=$(position_s); [[ -n $p ]] && (( p >= 1 )); }
wait_for "same-path playback did not advance" grew
(( $(position_s) < 30 )) || fail "old track id sought the new session"
echo "PASS same-path handoff rejects a stale SetPosition"
mpris_call org.mpris.MediaPlayer2.Quit
wait_for "last window leaked" unmapped
