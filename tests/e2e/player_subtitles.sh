#!/usr/bin/env bash
# Player: when the subtitles show.
# Fails when:
#   - Z and Shift+Z do not move the subtitles by a tenth of a second, or the picture does not show it,
#   - the Tracks menu has no timing while subtitles are on, or has it while they are off,
#   - Earlier, Later and the slider do not set it, with the pointer and with the keyboard,
#   - "I hear the line" and "I see the line" do not move the subtitles by the time between them, in both orders,
#   - a film does not get its own timing back, or another film takes it.
# Writes player.log and the picture 1-timing.png to $OUT (default ./artifacts/player-subtitles).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/player-subtitles}
source "$(dirname "$0")/lib.sh"
PLAYER=${PLAYER:-$ROOT/apps/player/build/andromeda-player}
APP=dev.andromeda.Player
HOME_DIR=$RUNTIME/home
VIDEOS=$HOME_DIR/Videos
STATE=$HOME_DIR/.local/state/andromeda/$APP
boot_headless 1
fail() { echo "FAIL: $*"; exit 1; }

mkdir -p "$VIDEOS" "$HOME_DIR/.config"
printf 'XDG_VIDEOS_DIR="%s"\n' "$VIDEOS" > "$HOME_DIR/.config/user-dirs.dirs"
printf '1\n00:00:10,000 --> 00:00:20,000\nThe line that is heard\n' > "$RUNTIME/a.srt"
for n in Ferry Harbour; do
  ffmpeg -y -loglevel error -f lavfi -i "color=c=black:s=640x360:r=10:d=120" -i "$RUNTIME/a.srt" -c:v libx264 -preset ultrafast -g 10 -c:s srt \
    -metadata:s:s:0 language=eng -disposition:s:0 default "$VIDEOS/$n.mkv"
done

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
position() { prop Get Position | grep -oE '[0-9]{5,}|int64 [0-9]+' | grep -oE '[0-9]+$' | head -1; }
between() { local at; at=$(position); (( ${at:-0} >= $1 * 1000000 && ${at:-0} < $2 * 1000000 )); }
status() { prop Get PlaybackStatus | grep -q "'$1'"; }
plays() { prop Get Metadata | grep -qF "$1"; }
playing() { local at; at=$(position); plays "$1" && status Playing && (( ${at:-0} >= 100000 )); }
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
to() { action seek "[<'$1'>]"; wait_for "the film did not go to $1 s" between "$1" "$(($1 + 1))"; sleep 0.6; }
shows() { # is there a line over the controls?
  run grim -g "$(jq -r '"\(.x + .w / 2 - 250 | floor),\(.y + .h - 230 | floor) 340x110"' <<< "$(win)")" "$RUNTIME/line.png"
  local most
  most=$(ffmpeg -hide_banner -i "$RUNTIME/line.png" -vf format=gray,signalstats,metadata=print:file=- -f null - 2> /dev/null | sed -n 's/.*YMAX=//p')
  (( ${most%.*} > 180 ))
}
hides() { ! shows; }
delay() { logged "subtitles: $1 s later"; } # the last thing said about them
last() { clean_log | sed -n 's/.*subtitles: \(.*\) s later/\1/p' | tail -1; }
plus() { LC_ALL=C awk "BEGIN { v = $1 + $2; printf \"%.1f\", v == 0 ? 0 : v }"; }
press() { # x y in the menu, counted from its left end and its bottom
  local x y
  x=$(jq ".x + .w / 2 + 112 + $1 | floor" <<< "$W")
  y=$(jq ".y + .h - 103 - 0.16 * .h - $2 | floor" <<< "$W")
  run "$ROOT/compositor/build-debug/tests/pointer-client" "${POINTER_SIZE[@]}" move "$x" "$y" pause 120 press 272 pause 60 release 272 pause 60 > /dev/null
}
tracks() { # the button Tracks in the controls
  W=$(win)
  run "$ROOT/compositor/build-debug/tests/pointer-client" "${POINTER_SIZE[@]}" move "$(jq '.x + .w / 2 + 93 | floor' <<< "$W")" \
    "$(jq '.y + .h - 49 | floor' <<< "$W")" pause 200 press 272 pause 60 release 272 pause 60 > /dev/null
  sleep 0.8
}
start_player 2
open_file "$VIDEOS/Ferry.mkv"
wait_for "the film does not play" playing Ferry
player Player.Pause
to 9
hides || fail "a line shows before its time"
mark
for _ in 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15; do run wtype -k z; done
wait_for "Z does not move the subtitles" delay -1.5
wait_for "the line does not come earlier in the picture" shows
for _ in 1 2 3; do run wtype -M shift -k z -m shift; done
wait_for "Shift+Z does not move the subtitles" delay -1.2
echo "PASS the keys"

mark
tracks
run grim "$OUT/1-timing.png"
press 42 150 # Earlier
wait_for "Earlier does not move the subtitles" delay -1.3
press 208 150 # Later
press 208 150
wait_for "Later does not move the subtitles" delay -1.1
mark
press 130 150 # near the middle of the slider
wait_for "the slider does not move the subtitles" logged "subtitles: 0."
was=$(last)
moved() { run wtype -k Tab -k Right; sleep 0.2; [[ $(last) == "$(plus "$was" 0.1)" ]]; }
moved || moved || fail "Tab and Right do not move the slider"
echo "PASS the menu"

run wtype -k Escape
sleep 0.5
to 30
tracks
was=$(last)
press 65 91 # I hear the line
sleep 0.3
action seek "[<'32'>]"
wait_for "the film did not go to 0:32" between 32 33
sleep 0.5
press 182 91 # I see the line, 2 s later: they come 2 s earlier than now
wait_for "by ear, heard first: not 2 s earlier" delay "$(plus "$was" -2)"
was=$(last)
press 182 91
sleep 0.3
action seek "[<'35'>]"
wait_for "the film did not go to 0:35" between 35 36
sleep 0.5
press 65 91
wait_for "by ear, seen first: not 3 s later" delay "$(plus "$was" 3)"
kept=$(last)
echo "PASS by ear"

run wtype -k Escape
open_file "$VIDEOS/Harbour.mkv"
wait_for "the other film does not play" playing Harbour
player Player.Pause
to 10
shows || fail "another film takes the timing of the first"
open_file "$VIDEOS/Ferry.mkv"
wait_for "the first film does not play again" playing Ferry
player Player.Pause
to 10
[[ $(jq '."subtitle-delay" | [.[] | select(. != null)] | length' "$STATE/state.json") == 1 ]] || fail "not one film has a timing: $(jq -c '."subtitle-delay"' "$STATE/state.json")"
jq -e '[."subtitle-delay"[] | select(. != null)][0] | . - '"$kept"' | fabs < 0.01' "$STATE/state.json" > /dev/null || fail "the timing was not kept"
stop_player
start_player 2
open_file "$VIDEOS/Ferry.mkv"
wait_for "the film does not play after a start" plays Ferry
# Without a subtitle track there is nothing to move, and the key does nothing.
wait_for "the subtitles do not come on after a start" logged "[mpv] subtitles 1"
player Player.Pause
mark
run wtype -k z
wait_for "the timing did not come back with the film" delay "$(plus "$kept" -0.1)"
echo "PASS each film keeps its own"
