#!/usr/bin/env bash
# Player: cropping and turning a video while it is cut.
# Fails when:
#   - C does not show the frame of the crop, or a corner that is dragged does not make it smaller,
#   - a cropped copy is not the part inside the frame, or has another size,
#   - R does not turn the video, or a copy that is only turned makes its pictures again, or is not turned,
#   - Ctrl+Z does not take a crop back in one step, or the arrow keys do not move the frame,
#   - a turned and cropped video does not join with one from a phone,
#   - the original changes.
# Writes the log, the copies and the pictures 1-crop.png to 3-joined.png to $OUT (default ./artifacts/player-crop-turn).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/player-crop-turn}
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
make "$VIDEOS/Trip.mp4" 640x360 4 "${X264[@]}"
make "$RUNTIME/lying.mp4" 480x270 2 "${X264[@]}"
ffmpeg -y -loglevel error -display_rotation 90 -i "$RUNTIME/lying.mp4" -c copy "$HOME_DIR/Phone.mp4"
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
frames() { ffprobe -loglevel error -select_streams v:0 -count_frames -show_entries stream=nb_read_frames -of csv=p=0 "$1" | tr -d ','; }
# As it is seen: with the turn that the file asks for.
size() { ffmpeg -hide_banner -nostdin -i "$1" -frames:v 1 -vf showinfo -f null - 2>&1 | grep -oE ' s:[0-9]+x[0-9]+' | head -1 | cut -d: -f2; }
# Every picture of COPY against the original through FILTER.
same_pictures() { # COPY FILTER
  local least
  [[ $(frames "$1") == 120 ]] || fail "$(basename "$1") has $(frames "$1") pictures, not 120"
  least=$(ffmpeg -hide_banner -nostdin -nostats -i "$VIDEOS/Trip.mp4" -i "$1" \
    -filter_complex "[0:v]$2,settb=1/30,setpts=N[old];[1:v]settb=1/30,setpts=N[new];[old][new]psnr" -f null - 2>&1 | grep -oE 'min:[0-9.inf]+' | cut -d: -f2)
  echo "$(basename "$1"): the picture that differs most is at $least dB"
  [[ $least == inf ]] || awk -v db="$least" 'BEGIN { exit !(db > 33) }' || fail "$(basename "$1"): not the part it should be ($least dB)"
}
saved() { logged "copy written in"; }
last() { clean_log | grep -oE "$1" | tail -1; }
read -ra POINTER_SIZE <<< "$(run "$ANDROMEDA" outputs --json | jq -r '.. | objects | select(.logical? != null) | "\(.logical.w) \(.logical.h)"' 2> /dev/null | head -1)"
[[ ${#POINTER_SIZE[@]} == 2 ]] || POINTER_SIZE=(1280 720)
pointer() { run "$ROOT/compositor/build-debug/tests/pointer-client" "${POINTER_SIZE[@]}" "$@" > /dev/null; }
# A point of the picture under the frame, in shares of its size, on the screen.
on_picture() { # X Y
  read -r _ _ _ _ _ px py pw _ ph <<< "$(last "the picture to crop at [0-9]+ [0-9]+, [0-9]+ x [0-9]+" | tr -d ',')"
  win | jq -r "\"\(.x + $px + $pw * $1 | round) \(.y + $py + $ph * $2 | round)\""
}

run env DBUS_SESSION_BUS_ADDRESS="$BUS" HOME="$HOME_DIR" XDG_CONFIG_HOME="$HOME_DIR/.config" \
  XDG_STATE_HOME="$HOME_DIR/.local/state" XDG_CACHE_HOME="$HOME_DIR/.cache" XDG_DATA_HOME="$HOME_DIR/.local/share" \
  ANDROMEDA_LOG_LEVEL=debug ANDROMEDA_PLAYER_MPV_OPTIONS="ao=null" "$PLAYER" "$VIDEOS/Trip.mp4" > "$LOG" 2>&1 &
wait_for "the video does not play" status Playing
wait_for "the library was not listed" logged "videos in"
key x
wait_for "X did not open the pieces" logged "cutting "
sleep 1

# The lower right corner to the middle: the upper left quarter stays.
key c
wait_for "C does not show the frame" logged "the picture to crop"
sleep 0.5
read -r FX FY <<< "$(on_picture 1 1)"
read -r TX TY <<< "$(on_picture 0.5 0.5)"
mark
pointer move "$FX" "$FY" pause 150 press 272 pause 60 move $((FX - 30)) $((FY - 20)) pause 60 move "$TX" "$TY" pause 300 release 272 pause 100
wait_for "a dragged corner does not crop" logged "of it"
read -r W H <<< "$(last "by 0 and [0-9.]+ x [0-9.]+ of it" | awk '{ print $4, $6 }')"
awk -v w="$W" -v h="$H" 'BEGIN { exit !(w > 0.48 && w < 0.52 && h > 0.48 && h < 0.52) }' || fail "$W x $H of the picture stays, not half of each side"
sleep 0.5
run grim "$OUT/1-crop.png"
mark
key -M ctrl s -m ctrl
wait_for "no cropped copy was written" saved
COPY="$VIDEOS/Trip (cropped).mp4"
[[ -e $COPY ]] || fail "the copy has another name: $(ls "$VIDEOS")"
SIZE=$(size "$COPY")
awk -F x '{ exit !($1 >= 308 && $1 <= 332 && $2 >= 172 && $2 <= 188) }' <<< "$SIZE" || fail "the copy is $SIZE large"
same_pictures "$COPY" "crop=${SIZE/x/:}:0:0"
[[ $(sha256sum < "$VIDEOS/Trip.mp4") == "$SUM" ]] || fail "the original changed"
wait_for "the video is not back" logged "cutting ended"
cp "$COPY" "$OUT/"
echo "PASS crop with the pointer"

# Turned alone: the pictures stay as they are.
mark
key x
wait_for "X did not open the pieces again" logged "cutting "
sleep 0.5
key r
wait_for "R does not turn" logged "turned by 1 and 1.000 x 1.000"
sleep 1
run grim "$OUT/2-turned.png"
mark
key -M ctrl s -m ctrl
wait_for "no turned copy was written" saved
COPY="$VIDEOS/Trip (turned).mp4"
[[ $(size "$COPY") == 360x640 ]] || fail "the turned copy is $(size "$COPY")"
logged " 0.0 s made again" || fail "a turn made pictures again: $(last "copy written.*")"
same_pictures "$COPY" "transpose=clock"
wait_for "the video is not back after the turn" logged "cutting ended"
echo "PASS turn without a new picture"

# The keyboard: smaller, then to the right; one undo for each key.
mark
key x
wait_for "X did not open the pieces a third time" logged "cutting "
sleep 0.5
key -M shift r -m shift
wait_for "Shift+R does not turn left" logged "turned by 3 and"
key c
sleep 0.5
mark
key -M shift -k Up -m shift
wait_for "Shift+Up does not make the crop lower" logged "turned by 3 and 1.000 x 0.990"
key -M shift -k Left -m shift
wait_for "Shift+Left does not make the crop narrower" logged "turned by 3 and 0.982 x 0.990"
key -k Right -k Down; sleep 0.3
mark
key -M ctrl z -m ctrl -M ctrl z -m ctrl -M ctrl z -m ctrl
wait_for "Ctrl+Z does not take the crop back" logged "turned by 3 and 1.000 x 0.990"
mark
action video.add-clip "[<['$HOME_DIR/Phone.mp4']>]"
wait_for "the clip was not added" logged "the new video: 2 pieces"
sleep 1.5
run grim "$OUT/3-joined.png"
mark
key -M ctrl s -m ctrl
wait_for "the clips were not joined" saved
JOINED="$VIDEOS/Trip (cut).mp4"
[[ $(size "$JOINED") == 360x632 || $(size "$JOINED") == 360x634 ]] || fail "the joined video is $(size "$JOINED")"
[[ $(frames "$JOINED") == 180 ]] || fail "the joined video has $(frames "$JOINED") pictures, not 180"
[[ $(ffmpeg -v error -i "$JOINED" -f null - 2>&1 | wc -l) == 0 ]] || fail "the joined video does not decode without a fault"
[[ $(sha256sum < "$VIDEOS/Trip.mp4") == "$SUM" ]] || fail "the original changed"
cp "$JOINED" "$OUT/"
echo "PASS keyboard, undo and a video from a phone"
player Quit
