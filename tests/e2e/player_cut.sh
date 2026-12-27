#!/usr/bin/env bash
# Player: cutting and joining videos.
# Fails when:
#   - X over a playing video does not open the pieces, or the video goes on under them,
#   - a key pressed as the cutting opens is lost,
#   - I, O, S and Delete do not begin, end, split and remove at the picture that is shown, or Ctrl+Z does not take it back,
#   - an end that is dragged with the pointer does not trim its piece,
#   - a saved copy misses a picture, shows one of what was cut off, or is not as long as its pieces,
#   - a cut in the middle of a long clip makes more of it again than the pictures up to the next key frame,
#   - a clip of another size, a turned one and one without sound do not join the first,
#   - the original changes, a copy replaces another one, or a stopped copy leaves a file,
#   - Escape loses the pieces: "Go on cutting" brings them back.
# Writes the log, the copies and the pictures 1-pieces.png to 3-joined.png to $OUT (default ./artifacts/player-cut).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/player-cut}
source "$(dirname "$0")/lib.sh"
PLAYER=${PLAYER:-$ROOT/apps/player/build/andromeda-player}
APP=dev.andromeda.Player
HOME_DIR=$RUNTIME/home
VIDEOS=$HOME_DIR/Videos
boot_headless 1
fail() { echo "FAIL: $*"; exit 1; }

mkdir -p "$VIDEOS" "$HOME_DIR/.config"
printf 'XDG_VIDEOS_DIR="%s"\nXDG_MUSIC_DIR="%s"\n' "$VIDEOS" "$HOME_DIR/Music" > "$HOME_DIR/.config/user-dirs.dirs"
# A picture every 1/30 s that is like no other, a key frame each second.
make() { # FILE SIZE SECONDS PRESET...
  ffmpeg -y -loglevel error -f lavfi -i "testsrc2=s=$2:r=30:d=$3" -f lavfi -i "sine=duration=$3:frequency=440" "${@:4}" "$1"
}
X264=(-c:v libx264 -preset veryfast -g 30 -pix_fmt yuv420p -c:a aac -shortest)
make "$VIDEOS/Trip.mp4" 640x360 12 "${X264[@]}"
make "$RUNTIME/lying.mp4" 480x270 4 "${X264[@]}"
ffmpeg -y -loglevel error -display_rotation 90 -i "$RUNTIME/lying.mp4" -c copy "$HOME_DIR/Phone.mp4"
ffmpeg -y -loglevel error -f lavfi -i "testsrc=s=320x240:r=25:d=3" -c:v libx264 -preset veryfast -pix_fmt yuv420p "$HOME_DIR/Silent.mkv"
make "$VIDEOS/Long.mp4" 1280x720 120 -c:v libx264 -preset ultrafast -g 30 -pix_fmt yuv420p -c:a aac -shortest
SUM=$(sha256sum < "$VIDEOS/Trip.mp4")

bus_info=$(dbus-daemon --config-file="$ROOT/tests/e2e/private-bus.conf" --fork --print-address=1 --print-pid=1)
BUS=$(sed -n 1p <<< "$bus_info")
BUS_PID=$(sed -n 2p <<< "$bus_info")
trap 'kill "$BUS_PID" 2> /dev/null || true; kill $(jobs -p) 2> /dev/null || true; wait 2> /dev/null; rm_runtime' EXIT
WAIT_S=15
LOG=$OUT/player.log
MARK=0
clean_log() { sed 's/\x1b\[[0-9;]*m//g' "$LOG"; }
mark() { MARK=$(wc -l < "$LOG"); }
logged() { clean_log | tail -n "+$((MARK + 1))" | grep -qF "$1"; }
prop() {
  DBUS_SESSION_BUS_ADDRESS=$BUS gdbus call --session -d org.mpris.MediaPlayer2.andromeda.Player \
    -o /org/mpris/MediaPlayer2 -m "org.freedesktop.DBus.Properties.$1" org.mpris.MediaPlayer2.Player "${@:2}" 2> /dev/null
}
status() { prop Get PlaybackStatus | grep -q "'$1'"; }
plays() { prop Get Metadata | grep -qF "$1"; }
player() {
  DBUS_SESSION_BUS_ADDRESS=$BUS gdbus call --session -d org.mpris.MediaPlayer2.andromeda.Player \
    -o /org/mpris/MediaPlayer2 -m "org.mpris.MediaPlayer2.$1" "${@:2}" > /dev/null
}
action() {
  DBUS_SESSION_BUS_ADDRESS=$BUS gdbus call --session -d "$APP" -o /dev/andromeda/Player \
    -m org.freedesktop.Application.ActivateAction "$1" "${2:-[]}" '{}' > /dev/null
}
win() { run "$ANDROMEDA" windows --json | jq -c "[.. | objects | select(.app_id? == \"$APP\")][0] // empty"; }
key() { run wtype "$@"; }
# A key, and what the pieces are then: their number and how long the new video is.
pieces() { # PIECES SECONDS WHAT KEY...
  mark
  key "${@:4}"
  wait_for "$3: not $1 pieces of $2 s" logged "the new video: $1 pieces, $2 s"
}
# To a time of the new video: seconds from its beginning, then pictures.
go() { # SECONDS [PICTURES]
  local i
  key -k Home
  for ((i = 0; i < $1; i++)); do key -M shift -k Right -m shift; done
  sleep 0.4 # its picture; the next one is found from there
  for ((i = 0; i < ${2:-0}; i++)); do key -k Right; done
  sleep 0.6
}
length() { ffprobe -loglevel error -show_entries format=duration -of csv=p=0 "$1"; }
frames() { ffprobe -loglevel error -select_streams v:0 -count_frames -show_entries stream=nb_read_frames -of csv=p=0 "$1" | tr -d ','; }
# Every picture of COPY against what ffmpeg cuts out of the original, picture by picture.
same_pictures() { # COPY FRAMES FILTER: the pictures of [0:v] that it should have, as [ref]
  local least
  [[ $(frames "$1") == "$2" ]] || fail "$(basename "$1") has $(frames "$1") pictures, not $2"
  least=$(ffmpeg -hide_banner -nostats -i "$VIDEOS/Trip.mp4" -i "$1" -filter_complex "$3;[1:v]settb=1/30,setpts=N[new];[ref]settb=1/30,setpts=N[old];[old][new]psnr" -f null - 2>&1 \
    | grep -oE 'min:[0-9.inf]+' | cut -d: -f2)
  echo "$(basename "$1"): the picture that differs most is at $least dB"
  [[ $least == inf ]] || awk -v db="$least" 'BEGIN { exit !(db > 36) }' || fail "$(basename "$1"): a picture is not the one it should be ($least dB)"
}
saved() { logged "copy written in"; }
no_part() { ! compgen -G "$VIDEOS/.*part*" > /dev/null; }

run env DBUS_SESSION_BUS_ADDRESS="$BUS" HOME="$HOME_DIR" XDG_CONFIG_HOME="$HOME_DIR/.config" \
  XDG_STATE_HOME="$HOME_DIR/.local/state" XDG_CACHE_HOME="$HOME_DIR/.cache" XDG_DATA_HOME="$HOME_DIR/.local/share" \
  ANDROMEDA_LOG_LEVEL=debug ANDROMEDA_PLAYER_MPV_OPTIONS="ao=null" "$PLAYER" "$VIDEOS/Trip.mp4" > "$LOG" 2>&1 &
wait_for "the video does not play" status Playing
wait_for "the library was not listed" logged "videos in"

# Keys that come as the cutting opens, before its panel is there.
sleep 1.4
player Player.Pause
sleep 0.5
key x
for _ in $(seq 500); do
  logged "cutting " && break
done
go 1
pieces 1 1.033 "end at 1 s, asked for at once" o
mark
key -k Escape
wait_for "Escape did not leave the cutting" logged "cutting ended"
mark
echo "PASS keys pressed at once count"

key x
wait_for "X did not open the pieces" logged "cutting /"
wait_for "the video goes on under them" status Paused

# Pictures 62 to 154, then 271 to 331: begin, end, split and remove at the picture that is shown, none of them a key frame.
go 2 2; pieces 1 9.933 "begin at picture 62" i
go 8 29; pieces 1 9.000 "end behind picture 331" o
go 3 3; pieces 2 9.000 "split at picture 155" s
go 6 29; pieces 3 9.000 "split at picture 271" s
key -M shift -k Left -m shift; sleep 0.3
# The pointer picks the piece in the middle, which is on both sides of the middle of the strip.
read -ra POINTER_SIZE <<< "$(run "$ANDROMEDA" outputs --json | jq -r '.. | objects | select(.logical? != null) | "\(.logical.w) \(.logical.h)"' 2> /dev/null | head -1)"
[[ ${#POINTER_SIZE[@]} == 2 ]] || POINTER_SIZE=(1280 720)
pointer() { run "$ROOT/compositor/build-debug/tests/pointer-client" "${POINTER_SIZE[@]}" "$@" > /dev/null; }
at() { # x y: from the middle of the window and up from its lower edge
  win | jq -r "\"\(.x + .w / 2 + ($1) | floor) \(.y + .h - ($2) | floor)\""
}
read -r MX SY <<< "$(at 0 93)"
pointer move "$MX" "$SY" pause 150 press 272 pause 60 release 272 pause 200
run grim "$OUT/1-pieces.png"
pieces 2 5.133 "remove the middle" -k Delete
pieces 3 9.000 "take it back" -M ctrl z -m ctrl
pieces 2 5.133 "do it again" -M ctrl -M shift z -m shift -m ctrl
mark
key -M ctrl s -m ctrl
wait_for "no copy was written" saved
COPY="$VIDEOS/Trip (cut).mp4"
same_pictures "$COPY" 154 "[0:v]trim=start_frame=62:end_frame=155[a];[0:v]trim=start_frame=271:end_frame=332[b];[a][b]concat=n=2:v=1:a=0[ref]"
awk -v s="$(length "$COPY")" 'BEGIN { exit !(s > 5.05 && s < 5.22) }' || fail "the copy is $(length "$COPY") s long"
[[ $(sha256sum < "$VIDEOS/Trip.mp4") == "$SUM" ]] || fail "the original changed"
wait_for "the video is not back" logged "cutting ended"
cp "$COPY" "$OUT/"
echo "PASS cut two parts out of a video"

# The pointer drags the beginning. The new copy goes beside the first one.
key x
wait_for "X did not open the pieces again" logged "cutting /"
sleep 1
read -r W <<< "$(win | jq -r .w)"
PANEL=$(awk -v w="$W" 'BEGIN { p = w * 0.83; if (p < 720) p = 720; if (p > w - 48) p = w - 48; print int(p) }')
read -r LX _ <<< "$(at "-($PANEL / 2 - 16 - 5)" 0)"
mark
pointer move "$LX" "$SY" pause 150 press 272 pause 60 move $((LX + 20)) "$SY" pause 60 move $((LX + 80)) "$SY" pause 60 move $((LX + 120)) "$SY" pause 400 release 272 pause 100
wait_for "the drag did not trim" logged "the new video: 1 pieces"
sleep 0.5
run grim "$OUT/2-dragged.png"
SECONDS_LEFT=$(clean_log | grep -oE "the new video: 1 pieces, [0-9.]+" | tail -1 | grep -oE "[0-9.]+$")
awk -v s="$SECONDS_LEFT" -v p="$PANEL" 'BEGIN { want = 12 - 120 / (p - 32) * 12; exit !(s > want - 0.15 && s < want + 0.15) }' || fail "the drag left $SECONDS_LEFT s"
mark
key -M ctrl s -m ctrl
wait_for "no second copy was written" saved
FRAMES=$(awk -v s="$SECONDS_LEFT" 'BEGIN { printf "%d", s * 30 + 0.5 }')
same_pictures "$VIDEOS/Trip (cut 2).mp4" "$FRAMES" "[0:v]trim=start_frame=$((360 - FRAMES))[ref]"
echo "PASS drag an end"

# Three clips that share neither size, rate, turn nor sound. Escape keeps the pieces for the button in the message.
key x
wait_for "X did not open the pieces a third time" logged "cutting /" # not the "cutting ended" of the copy before
sleep 1
go 1
pieces 1 1.033 "end at 1 s" o
mark
action video.add-clip "[<['$HOME_DIR/Phone.mp4', '$HOME_DIR/Silent.mkv']>]"
wait_for "the clips were not added" logged "the new video: 3 pieces"
sleep 2
run grim "$OUT/3-joined.png"
mark
key -k Escape
wait_for "Escape does not end the cutting" logged "cutting ended"
sleep 0.6
read -r BX BY <<< "$(at 95 150)"
for dy in 0 -20 20 -40 40 60; do
  logged "cutting /" && break
  pointer move "$BX" $((BY + dy)) pause 100 press 272 pause 60 release 272 pause 100
  sleep 0.5
done
logged "cutting /" || { run grim "$OUT/4-message.png"; fail "the message does not bring the pieces back"; }
mark
key -M ctrl s -m ctrl
wait_for "the clips were not joined" saved
JOINED="$VIDEOS/Trip (cut 3).mp4"
awk -v s="$(length "$JOINED")" 'BEGIN { exit !(s > 7.9 && s < 8.2) }' || fail "the joined video is $(length "$JOINED") s long, not 8"
[[ $(ffprobe -loglevel error -select_streams v:0 -show_entries stream=width,height -of csv=p=0 "$JOINED") == 640,360* ]] || fail "the joined video is not as large as its first clip"
[[ $(ffmpeg -v error -i "$JOINED" -f null - 2>&1 | wc -l) == 0 ]] || fail "the joined video does not decode without a fault"
cp "$JOINED" "$OUT/"
echo "PASS join three clips"

# A cut in a long clip copies nearly all of it; one that is stopped leaves nothing.
player Player.OpenUri "file://$VIDEOS/Long.mp4"
wait_for "the long clip does not play" plays Long
wait_for "the long clip does not play" status Playing
mark
key x
wait_for "X did not open the long clip" logged "cutting /"
go 1
key -k Right -k Right -k Right; sleep 0.5
pieces 1 118.900 "begin after 1.1 s" i
key -M ctrl s -m ctrl
sleep 0.2
key -k Escape
wait_for "Escape did not stop the copy" no_part
[[ ! -e "$VIDEOS/Long (cut).mp4" ]] || { saved || fail "a stopped copy is there"; rm "$VIDEOS/Long (cut).mp4"; key x; sleep 1; }
logged "cutting ended" && fail "stopping a copy ended the cutting too"
mark
sleep 0.5
key -M ctrl s -m ctrl
wait_for "the long clip was not cut" saved
MADE=$(clean_log | grep -oE "[0-9.]+ s made again" | tail -1 | grep -oE "^[0-9.]+")
awk -v m="$MADE" 'BEGIN { exit !(m < 1.01) }' || fail "$MADE s were made again for one cut"
echo "PASS a long clip: $MADE s made again; a stopped copy leaves nothing"
player Quit
