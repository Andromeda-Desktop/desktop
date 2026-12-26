#!/usr/bin/env bash
# Runs on a Mac with no network use: opens a local H.264/AAC clip in the Player cold through Launch Services, checks
# that a video frame was drawn and that audio decodes, then opens a second clip into the running app and checks that it
# plays. Logs and screenshots go to OUT. ffmpeg (brew) only makes the clips; the app never loads it.
# Usage: tools/macos/player-smoke.sh [APP] [OUT]
set -euo pipefail
app=${1:-/var/tmp/andromeda-macos/Andromeda Player.app}
out=${2:-/var/tmp/andromeda-macos/player-smoke}
log=$out/player.log
mkdir -p "$out"
codesign --verify --deep --strict "$app"

wait_for() {
  local tries=$(($1 * 5))
  shift
  while ! "$@" > /dev/null 2>&1; do
    tries=$((tries - 1))
    [ $tries -gt 0 ] || return 1
    sleep 0.2
  done
}
fail() {
  echo "player-smoke: $1" >&2
  tail -n 40 "$log" >&2 || true
  screencapture -x "$out/failure.png" || true
  exit 1
}
logged() { grep -qF -- "$1" "$log"; }
pcm_grows() { [ "$(wc -c < "$out/audio.wav" 2>/dev/null || echo 0)" -gt 200000 ]; }

clips=$(mktemp -d)
for tone in 440 880; do
  ffmpeg -nostdin -v error -f lavfi -i "testsrc2=s=640x360:r=25:d=30" -f lavfi -i "sine=f=$tone:d=30" \
    -c:v libx264 -pix_fmt yuv420p -c:a aac -shortest "$clips/clip $tone.mp4"
done

: > "$log"
# The log hides file names; the checks below look for the clips' names.
open -a "$app" --env ANDROMEDA_LOG_LEVEL=debug --env ANDROMEDA_LOG_PRIVATE=1 \
  --env "ANDROMEDA_PLAYER_MPV_OPTIONS=ao=pcm,ao-pcm-file=$out/audio.wav" \
  --stdout "$log" --stderr "$log" "$clips/clip 440.mp4"
wait_for 30 logged "clip 440.mp4" || fail "the cold open did not play the clip"
wait_for 20 logged "first macOS video frame" || fail "no video frame drawn"
wait_for 20 pcm_grows || fail "no decoded audio"
screencapture -x "$out/playing.png" || echo "player-smoke: no screenshot (screen recording permission)"

open -a "$app" "$clips/clip 880.mp4"
wait_for 20 logged "clip 880.mp4" || fail "the running app did not open the second clip"

osascript -e 'tell application id "dev.andromeda.Player" to quit' || true
wait_for 15 bash -c '! pgrep -x andromeda-player' || fail "Quit did not end the app"
echo "player-smoke: passed"
