#!/usr/bin/env bash
# A recording survives the end of the shell. Asked to quit (SIGTERM) the shell ends the file properly; killed (SIGKILL)
# it leaves a file that plays up to the last second or so. ANDROMEDA_RECORD_TEST_SOURCE stands in for the ScreenCast
# portal stream. Writes TERM.mp4 and KILL.mp4 to $OUT (default ./artifacts/screen-record-quit).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/screen-record-quit}
source "$(dirname "$0")/lib.sh"
boot_headless 1
export ANDROMEDA_RECORD_TEST_SOURCE=1
rm -f "$OUT"/*.mp4

for signal in TERM KILL; do
  SIGNAL=$signal with_noctalia '
    fail() { echo "FAIL: $*" >&2; exit 1; }
    shell=$(jobs -p | head -n 1)
    [[ $("$NOCTALIA" msg screen-record-toggle) == ok ]] || fail "recording did not start"
    poll_for 20 grep -q "microphone .*computer.s sound" "$OUT/noctalia.log" || fail "no first picture"
    sleep 4 # real time: the recorded length
    kill -s "$SIGNAL" "$shell"
    wait "$shell" 2> /dev/null || true
    cp "$(sed -n "s/.*recording to //p" "$OUT/noctalia.log" | tail -1)" "$OUT/$SIGNAL.mp4"
  '
done

# length FILE: the time of the last picture that can be read.
length() { ffprobe -v error -select_streams v -show_entries packet=pts_time -of csv=p=0 "$1" | sort -g | tail -n 1 | tr -d ,; }
term=$(length "$OUT/TERM.mp4") kill=$(length "$OUT/KILL.mp4")
echo "quit: $term s, killed: $kill s"
awk -v t="${term:-0}" 'BEGIN {exit !(t > 3.5)}' || { echo "FAIL: the end is missing after a quit"; exit 1; }
awk -v k="${kill:-0}" 'BEGIN {exit !(k > 1.5)}' || { echo "FAIL: nothing plays after a kill"; exit 1; }
[[ -z $(ffmpeg -v error -i "$OUT/KILL.mp4" -f null - 2>&1) ]] || { echo "FAIL: errors in the file"; exit 1; }
echo "PASS; artifacts: $OUT"
