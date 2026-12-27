#!/usr/bin/env bash
# Player: Home and Videos.
# Fails when:
#   - a film left before its end is not on Home, or a press on it does not go on from there,
#   - Back does not lead from a playing video to the page it was opened from,
#   - a video seen to its end stays, or the next one of its folder is not offered in its place,
#   - a video that is deleted keeps its card, or one that comes back with its drive gets none,
#   - "Remove from Keep Watching" leaves the card, or loses the place in the video,
#   - the section that was picked last is not the first page of the next start,
#   - Ctrl+O or the button in the header does not ask for a file, also while a video plays,
#   - 2,000 videos take longer than 5 s to list, or more pictures are made than the page shows.
# Writes the logs and the pictures 1-home.png, 2-next.png and 3-many.png to $OUT (default ./artifacts/player-home).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/player-home}
source "$(dirname "$0")/lib.sh"
PLAYER=${PLAYER:-$ROOT/apps/player/build/andromeda-player}
APP=dev.andromeda.Player
HOME_DIR=$RUNTIME/home
MUSIC=$HOME_DIR/Music
VIDEOS=$HOME_DIR/Videos
STATE=$HOME_DIR/.local/state/andromeda/$APP
boot_headless 1
fail() { echo "FAIL: $*"; exit 1; }

mkdir -p "$MUSIC/Album" "$VIDEOS/Trip" "$HOME_DIR/.config"
printf 'XDG_MUSIC_DIR="%s"\nXDG_VIDEOS_DIR="%s"\n' "$MUSIC" "$VIDEOS" > "$HOME_DIR/.config/user-dirs.dirs"
ffmpeg -y -loglevel error -f lavfi -i "sine=duration=30" -c:a flac -metadata title=Song -metadata artist=Mina -metadata album=Blossom "$MUSIC/Album/1.flac"
ffmpeg -y -loglevel error -f lavfi -i "testsrc2=s=320x180:r=10:d=200" -c:v libx264 -preset ultrafast -g 10 "$VIDEOS/Ferry.mp4"
for n in "01 Valley" "02 Lake" "10 Canyon"; do
  ffmpeg -y -loglevel error -f lavfi -i "testsrc=s=320x180:r=10:d=90" -c:v libx264 -preset ultrafast -g 10 "$VIDEOS/Trip/$n.mp4"
done

bus_info=$(dbus-daemon --config-file="$ROOT/tests/e2e/private-bus.conf" --fork --print-address=1 --print-pid=1)
BUS=$(sed -n 1p <<< "$bus_info")
BUS_PID=$(sed -n 2p <<< "$bus_info")
trap 'kill "$BUS_PID" 2> /dev/null || true; kill $(jobs -p) 2> /dev/null || true; wait 2> /dev/null; rm_runtime' EXIT
WAIT_S=10
DBUS_SESSION_BUS_ADDRESS=$BUS dbus-monitor --session "interface='org.freedesktop.portal.FileChooser'" > "$OUT/chooser.txt" 2>&1 &
asked() { (( $(grep -c "member=OpenFile" "$OUT/chooser.txt") >= $1 )); }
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
listed() { logged "library: 1 albums" && logged "$1 videos in"; }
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
CARD=(400 160) # the first card of Keep watching

start_player 4
open_file "$VIDEOS/Ferry.mp4"
wait_for "the film does not play" playing Ferry
action seek "[<'80'>]"
wait_for "the film did not go to 1:20" between 79 95
mark
back
wait_for "Back does not leave the video" status Stopped
wait_for "a film left before its end is not kept" logged "1 videos to go on with, 0 next"
sleep 1.5
run grim "$OUT/1-home.png"
click "${CARD[@]}"
wait_for "a press on the card does not play the film" playing Ferry
wait_for "the film does not go on where it was left" between 79 110
echo "PASS a film left and gone on with"

run wtype -M ctrl -k o -m ctrl
wait_for "Ctrl+O does not ask for a file while a video plays" asked 1
back
wait_for "Back does not leave the video" status Stopped

open_file "$VIDEOS/Trip/01 Valley.mp4"
wait_for "the first of the folder does not play" playing Valley
action seek "[<'88'>]"
wait_for "the next video of the folder does not follow" playing Lake
mark
back
wait_for "the next one of the folder is not offered" logged "2 videos to go on with, 1 next"
sleep 1.5
run grim "$OUT/2-next.png"
click "${CARD[@]}"
wait_for "the next video does not play from its card" playing Lake
action seek "[<'40'>]"
wait_for "the next video did not go to 0:40" between 39 55
back
wait_for "a next video that was begun is not kept as one" logged "2 videos to go on with, 0 next"
echo "PASS the next one of a folder"

mark
mv "$VIDEOS/Ferry.mp4" "$RUNTIME/away.mp4"
wait_for "a film that is gone keeps its card" logged "1 videos to go on with, 0 next"
mark
mv "$RUNTIME/away.mp4" "$VIDEOS/Ferry.mp4"
wait_for "a film that came back has no card" logged "2 videos to go on with, 0 next"
sleep 1
mark
click "${CARD[@]}" 273
sleep 1
run wtype -k Up -k Return # the last row: Remove from Keep Watching
wait_for "a removed video keeps its card" logged "1 videos to go on with, 0 next"
[[ $(jq '[.resume[] | select(. != null)] | length' "$STATE/state.json") == 2 ]] || fail "a removed video lost its place"
echo "PASS cards go and come with their files"

click -160 24 # Open, left of the window's three buttons
click -140 24
click -120 24
wait_for "the button in the header does not ask for a file" asked 2
sleep 1
action library.search "[<'canyon'>]"
sleep 1
run wtype -M ctrl -k f -m ctrl
run wtype -k Return
wait_for "a search does not find a video" playing Canyon
back
wait_for "Back does not leave the video" status Stopped
echo "PASS Open, and a video found"

click 60 178 # Songs
sleep 0.5
stop_player
[[ $(jq -r .player.section "$STATE/state.json") == songs ]] || fail "the picked section is not remembered: $(jq -c .player "$STATE/state.json")"
mkdir -p "$VIDEOS/Many"
for i in $(seq 1996); do ln "$VIDEOS/Trip/02 Lake.mp4" "$VIDEOS/Many/Clip $i.mp4"; done
rm -rf "$HOME_DIR/.cache/andromeda/shell/thumbnails"
SECONDS=0
start_player 2000
(( SECONDS <= 5 )) || fail "2,000 videos took $SECONDS s"
action library.show-section "[<'videos'>]"
sleep 4
run grim "$OUT/3-many.png"
made=$(find "$HOME_DIR/.cache" -name '*.webp' | wc -l)
(( made >= 4 && made <= 60 )) || fail "$made pictures made for one page"
stop_player
echo "PASS 2,000 videos, $made pictures"
