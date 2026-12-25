#!/usr/bin/env bash
# Usage: measure-recording.sh [seconds=30]
# Counts the pictures a screen recording leaves out at 1080p60. Run it inside Andromeda on a 60 Hz screen, with nothing
# else recording. It plays a moving test video full screen with mpv, records that screen, and reads the file back. The
# recording and the test video are kept in a new folder in /tmp, whose name is printed at the end.
set -euo pipefail
seconds=${1:-30}
shell=${SHELL_BIN:-andromeda-shell}
for tool in "$shell" mpv ffmpeg ffprobe awk; do
  command -v "$tool" > /dev/null || { echo "missing: $tool"; exit 1; }
done
[[ $("$shell" msg screen-record-status) == off ]] || { echo "a recording is running; stop it first"; exit 1; }

folder=$(mktemp -d /tmp/measure-recording.XXXX)
echo "Making a test video ..."
ffmpeg -v error -f lavfi -i "testsrc2=s=1920x1080:r=60:d=$((seconds + 25))" -c:v libx264 -preset ultrafast -crf 18 \
  -pix_fmt yuv420p "$folder/test.mp4"
videos=$(xdg-user-dir VIDEOS 2> /dev/null || echo "$HOME/Videos")
touch "$folder/start"

mpv --fs --no-audio --really-quiet --video-sync=display-resample "$folder/test.mp4" &
player=$!
started=0
cleanup() {
  if (( started )) && [[ $("$shell" msg screen-record-status 2> /dev/null) == on ]]; then
    "$shell" msg screen-record-toggle > /dev/null 2>&1 || true
  fi
  kill "$player" 2> /dev/null || true
}
trap cleanup EXIT
sleep 2
started=1
"$shell" msg screen-record-toggle
file=
for _ in $(seq 150); do
  file=$(find "$videos" -maxdepth 1 -name 'Recording_*.mp4' -newer "$folder/start" -size +0 | sort | tail -n 1)
  [[ -z $file ]] || break
  sleep 0.1
done
[[ -n $file ]] || { echo "the recording did not start"; exit 1; }
echo "Recording for $seconds seconds ..."
cpu() { awk '{print $14 + $15}' "/proc/$1/stat"; }
pid=$(pgrep -xo "$(basename "$shell" | cut -c 1-15)")
before=$(cpu "$pid")
sleep "$seconds"
after=$(cpu "$pid")
"$shell" msg screen-record-toggle
started=0
sleep 3

ffprobe -v error -select_streams v -show_entries packet=pts_time -of csv=p=0 "$file" | tr -d , | sort -g > "$folder/times"
# The first and the last second are left out: the start, and the repeated last picture.
awk '{t[NR] = $1} END {
  first = t[1] + 1; last = t[NR] - 1
  for (i = 2; i <= NR; i++) if (t[i-1] >= first && t[i] <= last) {
    gap = t[i] - t[i-1]; n++; sum += gap
    if (gap > worst) worst = gap
    if (gap > 0.025) { late++; missing += int(gap * 60 + 0.5) - 1 }
  }
  if (n == 0) { print "no pictures"; exit 1 }
  printf "pictures: %d at %.1f a second\nleft out: %d, in %d places\nlongest gap: %.1f ms\n", n, n / sum, missing, late, worst * 1000
}' "$folder/times"
awk -v a="$after" -v b="$before" -v s="$seconds" -v hz="$(getconf CLK_TCK)" \
  'BEGIN {printf "shell while recording: %.1f %% of one core\n", 100 * (a - b) / hz / s}'
ffprobe -v error -show_entries stream=codec_name,width,height -of csv=p=0 "$file"
cp "$file" "$folder/"
echo "Encoder and encoder's own count: look for \"encoding with\" and \"left out\" in the shell's log."
echo "Kept in $folder. The recording is also at $file"
