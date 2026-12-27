#!/usr/bin/env bash
# Player shows the songs and videos of the whole computer, from the file index, with nothing to set up.
# Fails when:
#   - it waits for an index that is not there, or needs a new start once there is one,
#   - a song or a film in Downloads, in the home folder or on a second drive is missing, or is there twice,
#   - a sound, a voice message, a ringtone, the film of a game or of a project, the sample of a film, the moving part of
#     a photo, a hidden file or one in the trash is there,
#   - a file that comes to Downloads needs more than a few seconds, or one that is deleted stays,
#   - the songs of a drive stay when it is gone, or all their tags are read again when it is back,
#   - what was found goes away with the index.
# Writes the logs and the pictures 1-songs.png and 2-videos.png to $OUT (default ./artifacts/player-finds).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/player-finds}
source "$(dirname "$0")/lib.sh"
PLAYER=${PLAYER:-$ROOT/apps/player/build/andromeda-player}
INDEX=${INDEX:-$ROOT/indexer/build/andromeda-index}
APP=dev.andromeda.Player
HOME_DIR=$RUNTIME/home
DRIVE="$RUNTIME/Blue Disk"
boot_headless 1
fail() { echo "FAIL: $*"; exit 1; }

mkdir -p "$HOME_DIR"/{Music/Album,Videos,Downloads/Ferry/Sample,.config,.cache-films,Pictures/Camera} \
  "$HOME_DIR"/{Phone/Ringtones,Games/Quest/data,Projects/site,Projects/app/.git} "$HOME_DIR/.local/share/Trash/files" "$DRIVE/Films/Dark/S01" "$DRIVE/Songs"
printf 'XDG_MUSIC_DIR="$HOME/Music"\nXDG_VIDEOS_DIR="$HOME/Videos"\nXDG_DOWNLOAD_DIR="$HOME/Downloads"\nXDG_PICTURES_DIR="$HOME/Pictures"\n' \
  > "$HOME_DIR/.config/user-dirs.dirs"
sound() { # seconds channels file [ffmpeg options]
  ffmpeg -y -loglevel error -f lavfi -i "sine=duration=$1" -ac "$2" -b:a 64k "${@:4}" "$3"
}
sound 30 2 "$HOME_DIR/Music/Album/1.flac" -metadata title=Blossom -metadata artist=Mina -metadata album=Spring
# Songs.
sound 30 1 "$HOME_DIR/Downloads/song one.mp3" -metadata "title=Himal" -metadata artist=Asha
sound 90 2 "$HOME_DIR/Downloads/No Name Song.mp3"
sound 40 2 "$DRIVE/Songs/drive.flac" -metadata title=Karnali -metadata artist=Bipul -metadata album=Rivers
cp -p "$HOME_DIR/Music/Album/1.flac" "$HOME_DIR/Downloads/1.flac" # a second copy
# None.
sound 90 1 "$HOME_DIR/Downloads/note to self.mp3"
sound 3 2 "$HOME_DIR/Downloads/ding.mp3"
sound 90 2 "$HOME_DIR/Downloads/PTT-20261226-WA0001.opus"
sound 90 2 "$HOME_DIR/Phone/Ringtones/Marimba.mp3" -metadata artist=Phone
sound 90 2 "$HOME_DIR/Games/Quest/data/theme.ogg" -metadata artist=Quest
echo x > "$HOME_DIR/Games/Quest/data.pak"
film() { ffmpeg -y -loglevel error -f lavfi -i "testsrc2=s=320x180:r=10:d=${2:-20}" -c:v libx264 -preset ultrafast -metadata "comment=$1" "$1"; }
film "$HOME_DIR/Videos/Birthday.mp4"
# Films.
film "$HOME_DIR/Downloads/Ferry/Ferry.2019.mkv"
film "$HOME_DIR/Loose clip.webm.mp4"
film "$DRIVE/Films/Dark/S01/E01.mkv"
film "$DRIVE/Films/Dark/S01/E02.mkv"
film "$HOME_DIR/Pictures/Camera/VID_2.mp4"
# None.
film "$HOME_DIR/Downloads/Ferry/Sample/sample.mkv" 5
film "$HOME_DIR/Pictures/Camera/IMG_1.MOV" 3
echo x > "$HOME_DIR/Pictures/Camera/IMG_1.HEIC"
film "$HOME_DIR/Games/Quest/data/intro.mp4"
film "$HOME_DIR/Projects/site/hero.mp4"
echo '{}' > "$HOME_DIR/Projects/site/package.json"
film "$HOME_DIR/Projects/app/demo.mp4"
echo x > "$HOME_DIR/Projects/app/.git/HEAD"
film "$HOME_DIR/.cache-films/x.mp4"
film "$HOME_DIR/.local/share/Trash/files/old.mp4"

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
action() {
  DBUS_SESSION_BUS_ADDRESS=$BUS gdbus call --session -d "$APP" -o /dev/andromeda/Player \
    -m org.freedesktop.Application.ActivateAction "$1" "${2:-[]}" '{}' > /dev/null
}
unmapped() { [[ -z $(run "$ANDROMEDA" windows --json | jq -c "[.. | objects | select(.app_id? == \"$APP\")][0] // empty") ]]; }
INDEX_PID=
start_index() { # roots...
  env XDG_RUNTIME_DIR="$RUNTIME" HOME="$HOME_DIR" XDG_CONFIG_HOME="$HOME_DIR/.config" XDG_STATE_HOME="$HOME_DIR/.local/state" \
    "$INDEX" serve "$@" > "$OUT/index.log" 2>&1 &
  INDEX_PID=$!
}
stop_index() { kill "$INDEX_PID"; wait "$INDEX_PID" 2> /dev/null || true; }
start_player() {
  MARK=0
  run env DBUS_SESSION_BUS_ADDRESS="$BUS" HOME="$HOME_DIR" XDG_CONFIG_HOME="$HOME_DIR/.config" \
    XDG_STATE_HOME="$HOME_DIR/.local/state" XDG_CACHE_HOME="$HOME_DIR/.cache" XDG_DATA_HOME="$HOME_DIR/.local/share" \
    ANDROMEDA_LOG_LEVEL=debug ANDROMEDA_PLAYER_MPV_OPTIONS="ao=null" "$PLAYER" > "$LOG" 2>&1 &
}
songs() { logged "library: $1 albums, $2 tracks,"; }
videos() { logged "$1 videos in $2 groups"; }

start_player
wait_for "without an index the Music folder is not listed" songs 1 1
wait_for "without an index the Videos folder is not listed" videos 1 1

# Player tries again by itself.
start_index "$HOME_DIR" "$DRIVE"
wait_for "the songs elsewhere are not there: $(clean_log | grep library: | tail -1)" songs 2 4
wait_for "the videos elsewhere are not there: $(clean_log | grep 'videos in' | tail -1)" videos 6 2
echo "found: 3 songs and 5 films elsewhere, none of the 13 that are no songs and films"
action library.show-section "[<'songs'>]"
sleep 1
run "$ANDROMEDA" settle > /dev/null
run grim "$OUT/1-songs.png"
action library.show-section "[<'videos'>]"
sleep 1
run "$ANDROMEDA" settle > /dev/null
run grim "$OUT/2-videos.png"

mark
sound 80 2 "$RUNTIME/new.mp3"
mv "$RUNTIME/new.mp3" "$HOME_DIR/Downloads/A new one.mp3"
wait_for "a new song in Downloads does not come" songs 2 5
mark
rm "$HOME_DIR/Downloads/A new one.mp3" "$HOME_DIR/Loose clip.webm.mp4"
wait_for "a deleted song stays" songs 2 4
wait_for "a deleted video stays" videos 5 2
echo "live: a file that comes or goes is seen"

# The index goes away: what was found stays. It comes back without the drive.
mark
stop_index
sleep 1
! logged "library:" || fail "the songs went with the index"
start_index "$HOME_DIR"
wait_for "the songs of a drive that is gone stay" songs 1 3
wait_for "the videos of a drive that is gone stay" videos 3 1
mark
stop_index
start_index "$HOME_DIR" "$DRIVE"
wait_for "the songs of the drive are not back" songs 2 4
logged "scan read 0 files" || fail "the tags of the drive were read again: $(clean_log | grep 'scan read' | tail -1)"
echo "drive: its songs go and come with it"

# The next start: everything at once, in one step.
DBUS_SESSION_BUS_ADDRESS=$BUS gdbus call --session -d org.mpris.MediaPlayer2.andromeda.Player -o /org/mpris/MediaPlayer2 \
  -m org.mpris.MediaPlayer2.Quit > /dev/null
wait_for "the player did not quit" unmapped
start_player
wait_for "the next start does not list everything" songs 2 4
! songs 1 1 || fail "the next start showed the Music folder first, then the rest"
echo PASS
