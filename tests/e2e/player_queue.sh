#!/usr/bin/env bash
# Player: the playing bar and Up next.
# Fails when:
#   - Play Next and Play Last do not put a song behind the playing one and behind the songs added before,
#   - shuffle does not keep the playing song and the added ones, or off does not bring the album's order back,
#   - Delete, Alt+Down or Clear in Up next do not change what plays, or a held Ctrl+U opens and closes it repeatedly,
#   - the queue, its place, the second in the song or "Repeat: All" are gone after a restart, or it starts to play by itself.
# Writes the logs, queue.json and the pictures 1-bar.png, 2-up-next.png, 3-narrow.png and 4-restart.png to $OUT
# (default ./artifacts/player-queue).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/player-queue}
source "$(dirname "$0")/lib.sh"
PLAYER=${PLAYER:-$ROOT/apps/player/build/andromeda-player}
APP=dev.andromeda.Player
HOME_DIR=$RUNTIME/home
MUSIC=$HOME_DIR/Music
QUEUE=$HOME_DIR/.local/state/andromeda/$APP/queue.json
boot_headless 1
fail() { echo "FAIL: $*"; exit 1; }

mkdir -p "$MUSIC" "$HOME_DIR/.config"
printf 'XDG_MUSIC_DIR="%s"\n' "$MUSIC" > "$HOME_DIR/.config/user-dirs.dirs"
album() { # artist album paper ink title...
  local artist=$1 album=$2 paper=$3 ink=$4 n=0 title
  shift 4
  mkdir -p "$MUSIC/$album"
  ffmpeg -y -loglevel error -f lavfi -i "color=c=$paper:s=400x400" -vf "drawbox=x=60:y=140:w=280:h=120:color=$ink:t=fill" \
    -frames:v 1 "$MUSIC/$album/cover.png"
  for title in "$@"; do
    n=$((n + 1))
    ffmpeg -y -loglevel error -f lavfi -i "sine=frequency=$((200 + n * 40)):duration=90" -c:a flac -metadata title="$title" \
      -metadata artist="$artist" -metadata album="$album" -metadata track=$n "$MUSIC/$album/0$n.flac"
  done
}
album "The Low Hills" "Market days" 0xC96F3B 0xF2D9B0 "Below the fold" "Paper boats" "Third stall" "Long shade" "Closing time"
album "Oona Vale" "Low light" 0x23402F 0xB9C98A "Moss" "Embers"

bus_info=$(dbus-daemon --config-file="$ROOT/tests/e2e/private-bus.conf" --fork --print-address=1 --print-pid=1)
BUS=$(sed -n 1p <<< "$bus_info")
BUS_PID=$(sed -n 2p <<< "$bus_info")
trap 'kill "$BUS_PID" 2> /dev/null || true; kill $(jobs -p) 2> /dev/null || true; wait 2> /dev/null; rm_runtime' EXIT
WAIT_S=10
LOG=first
clean_log() { sed 's/\x1b\[[0-9;]*m//g' "$OUT/$LOG.log"; }
logged() { clean_log | grep -qF "$1"; }
win() { run "$ANDROMEDA" windows --json | jq -c "[.. | objects | select(.app_id? == \"$APP\")][0] // empty"; }
unmapped() { [[ -z $(win) ]]; }
prop() { # Get|Set property [value]
  DBUS_SESSION_BUS_ADDRESS=$BUS gdbus call --session -d org.mpris.MediaPlayer2.andromeda.Player \
    -o /org/mpris/MediaPlayer2 -m "org.freedesktop.DBus.Properties.$1" org.mpris.MediaPlayer2.Player "${@:2}" 2> /dev/null
}
is() { prop Get "$1" | grep -qF "<$2>"; }
title() { prop Get Metadata | grep -qF "'xesam:title': <'$1'>"; }
player() { # method
  DBUS_SESSION_BUS_ADDRESS=$BUS gdbus call --session -d org.mpris.MediaPlayer2.andromeda.Player \
    -o /org/mpris/MediaPlayer2 -m "org.mpris.MediaPlayer2.$1" > /dev/null
}
action() {
  DBUS_SESSION_BUS_ADDRESS=$BUS gdbus call --session -d "$APP" -o /dev/andromeda/Player \
    -m org.freedesktop.Application.ActivateAction "$1" "${2:-[]}" '{}' > /dev/null
}
start_player() {
  LOG=$1
  run env DBUS_SESSION_BUS_ADDRESS="$BUS" HOME="$HOME_DIR" XDG_CONFIG_HOME="$HOME_DIR/.config" \
    XDG_STATE_HOME="$HOME_DIR/.local/state" XDG_CACHE_HOME="$HOME_DIR/.cache" ANDROMEDA_LOG_LEVEL=debug \
    ANDROMEDA_PLAYER_MPV_OPTIONS="ao=null" "$PLAYER" > "$OUT/$LOG.log" 2>&1 &
  wait_for "the library did not list both albums" logged "library: 2 albums, 7 tracks"
}
# The queue on disk as the files' names, the playing one in brackets.
order() { jq -r '.queue | .current as $c | [.items | to_entries[] | (.value | split("/")[-2:] | join("/") | rtrimstr(".flac")) as $n | if .key == $c then "[\($n)]" else $n end] | join(" ")' "$QUEUE" 2> /dev/null; }
queue_is() { [[ $(order) == "$1" ]]; }
M="Market days"
song_menu() { # words, menu row counted from 1
  run wtype -M ctrl -k f -m ctrl
  run wtype -M ctrl -k a -m ctrl
  run wtype -d 40 "$1"
  sleep 0.4
  run wtype -k Down
  sleep 0.2
  run wtype -k Menu
  sleep 0.8
  for ((i = 0; i < $2; i++)); do run wtype -k Down; done
  run wtype -k Return
  sleep 0.3
}

start_player first
action library.play-album "[<'Market days'>]"
wait_for "the album did not start" title "Below the fold"
wait_for "the album is not the queue" queue_is "[$M/01] $M/02 $M/03 $M/04 $M/05"
sleep 0.6
run grim "$OUT/1-bar.png"
song_menu "moss" 1
wait_for "Play Next did not put the song behind the playing one" queue_is "[$M/01] Low light/01 $M/02 $M/03 $M/04 $M/05"
song_menu "embers" 2
wait_for "Play Last did not put the song behind the added one" queue_is "[$M/01] Low light/01 Low light/02 $M/02 $M/03 $M/04 $M/05"
echo "PASS Play Next and Play Last"

prop Set Shuffle "<true>" > /dev/null
shuffled() { [[ $(order) == "[$M/01] Low light/01 Low light/02 "* && $(jq .queue.shuffled "$QUEUE") == true ]]; }
wait_for "shuffle lost the playing song or the added ones: $(order)" shuffled
player Player.Next
wait_for "the added song does not follow" title "Moss"
prop Set Shuffle "<false>" > /dev/null
wait_for "the album's order did not come back: $(order)" queue_is "$M/01 [Low light/01] Low light/02 $M/02 $M/03 $M/04 $M/05"
echo "PASS shuffle on and off while an added song plays"

run wtype -k Escape
REBUILDS=$(clean_log | grep -c 'rebuild')
# Held for a while, as after a slow frame: it opens once.
run wtype -M ctrl -P u -s 1300 -p u -m ctrl
sleep 1
[[ $(clean_log | grep -c 'rebuild') -lt $((REBUILDS + 6)) ]] || fail "a held key opened and closed Up next again and again"
run grim "$OUT/2-up-next.png"
w=$(win)
# The second song under the heading of the album's rest.
run "$ROOT/compositor/build-debug/tests/pointer-client" 1280 720 move "$(jq '.x + .w - 200' <<< "$w")" "$(jq '.y + 240' <<< "$w")" \
  pause 200 press 273 pause 60 release 273 > /dev/null
sleep 0.5
run grim "$OUT/2-menu.png"
run wtype -k Escape
sleep 0.4
run wtype -k Delete
wait_for "Delete did not take the third song out: $(order)" queue_is "$M/01 [Low light/01] Low light/02 $M/02 $M/04 $M/05"
run wtype -M alt -k Down -m alt
wait_for "Alt+Down did not move the song: $(order)" queue_is "$M/01 [Low light/01] Low light/02 $M/02 $M/05 $M/04"
# The first song by its handle to the end of the list.
X=$(jq '.x + .w - 28' <<< "$w")
Y=$(jq '.y + 109' <<< "$w")
run "$ROOT/compositor/build-debug/tests/pointer-client" 1280 720 move "$X" $((Y - 4)) pause 300 move "$X" "$Y" pause 200 press 272 pause 100 \
  move "$X" $((Y + 40)) pause 100 move "$X" $((Y + 240)) pause 100 move "$X" $((Y + 243)) pause 100 release 272 > /dev/null
wait_for "dragging the added song to the end did not move it: $(order)" queue_is "$M/01 [Low light/01] $M/02 $M/05 $M/04 Low light/02"
echo "PASS Up next: Delete, Alt+Down and a song dragged to the end"
player Player.Next
wait_for "the new order does not play" title "Paper boats"
player Player.Previous
wait_for "Previous does not go back" title "Moss"

prop Set LoopStatus "<'Playlist'>" > /dev/null
action seek "[<'40'>]"
sleep 6
player Quit
wait_for "the player did not quit" unmapped
cp "$QUEUE" "$OUT/queue.json"
before=$(order)
start_player second
wait_for "the song of the last start is not there" title "Moss"
is PlaybackStatus "'Paused'" || fail "the queue started to play by itself"
position() { prop Get Position | grep -oE '[0-9]+' | tail -n 1 | awk '{print int($1 / 1000000)}'; }
at() { local p; p=$(position); [[ -n $p ]] && ((p >= 40 && p <= 52)); }
wait_for "the song does not stand where it was left but at $(position) s" at
wait_for "Repeat: All is gone" is LoopStatus "'Playlist'"
[[ $(order) == "$before" ]] || fail "another queue after the restart: $(order)"
sleep 0.5
run grim "$OUT/4-restart.png"
player Player.Play
wait_for "Play does not go on" is PlaybackStatus "'Playing'"
player Player.Next
wait_for "Next does not follow the queue" title "Paper boats"
echo "PASS the queue after a restart"
# Clear, at the right of the heading.
run "$ROOT/compositor/build-debug/tests/pointer-client" 1280 720 move "$(jq '.x + .w - 32' <<< "$w")" "$(jq '.y + 60' <<< "$w")" pause 200 \
  press 272 pause 60 release 272 > /dev/null
wait_for "Clear left songs behind the playing one: $(order)" queue_is "$M/01 Low light/01 [$M/02]"
sleep 0.5
run grim "$OUT/5-cleared.png"
echo "PASS Clear"
