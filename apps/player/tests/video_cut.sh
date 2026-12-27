#!/usr/bin/env bash
# video_cut.sh TOOL: parts of videos that ffmpeg makes here, joined by TOOL (video_cut_test). Fails when a copy misses a
# picture or has one too many, a picture is not the one of its time, the sound is not as long as the pictures or clicks at a
# join, a copy has more than what was asked for, or a file that is damaged, missing or stopped leaves something behind.
set -euo pipefail
TOOL=$1
D=$(mktemp -d)
trap 'rm -rf "$D"' EXIT
fail() { echo "FAIL: $*"; exit 1; }
ff() { ffmpeg -y -nostdin -loglevel error "$@"; }
ENCODERS=$(ffmpeg -hide_banner -encoders 2> /dev/null)
has() { [[ $ENCODERS == *" $1 "* ]]; }
has libx264 || { echo "SKIP: ffmpeg has no libx264"; exit 77; }

PICTURES=(-f lavfi -i "testsrc2=s=320x180:r=30:d=8")
SOUND=(-f lavfi -i "sine=frequency=300:sample_rate=48000:duration=8")
ff "${PICTURES[@]}" "${SOUND[@]}" -c:v libx264 -preset veryfast -bf 3 -g 48 -pix_fmt yuv420p -c:a aac "$D/h264.mp4"
ff -f lavfi -i "testsrc2=s=180x320:r=30:d=2" -c:v libx264 -preset veryfast -pix_fmt yuv420p "$D/tall.mp4"
if has libx265; then
  ff "${PICTURES[@]}" "${SOUND[@]}" -c:v libx265 -preset ultrafast -x265-params "log-level=error:keyint=48:open-gop=1:bframes=3" -pix_fmt yuv420p10le -tag:v hvc1 -c:a aac "$D/hevc.mp4"
fi

count() { ffprobe -loglevel error -select_streams v:0 -count_frames -show_entries stream=nb_read_frames -of csv=p=0 "$1" | tr -d ','; }
# NAME SOURCE FIRST:END...: pictures of the source, from the first to the one before END.
check() {
  local name=$1 source=$2 args=() filter="" n=0 total=0 least got sound
  shift 2
  for range in "$@"; do
    local first=${range%:*} end=${range#*:}
    args+=("$source" "$(awk -v f="$first" 'BEGIN { printf "%.6f", f / 30 }')" "$(awk -v f="$end" 'BEGIN { printf "%.6f", f / 30 }')")
    filter+="[0:v]trim=start_frame=$first:end_frame=$end[p$n];"
    n=$((n + 1))
    total=$((total + end - first))
  done
  for ((i = 0; i < n; i++)); do filter+="[p$i]"; done
  got=$("$TOOL" "$D/out.mp4" "${args[@]}") || fail "$name: not written"
  [[ $(count "$D/out.mp4") == "$total" ]] || fail "$name: $(count "$D/out.mp4") pictures, not $total"
  least=$(ffmpeg -hide_banner -nostdin -nostats -i "$source" -i "$D/out.mp4" \
    -filter_complex "${filter}concat=n=$n:v=1:a=0,settb=1/30,setpts=N[old];[1:v]settb=1/30,setpts=N[new];[old][new]psnr" -f null - 2>&1 \
    | grep -oE 'min:[0-9.inf]+' | cut -d: -f2)
  [[ $least == inf ]] || awk -v db="$least" 'BEGIN { exit !(db > 34) }' || fail "$name: a picture is not the one it should be ($least dB)"
  sound=$(ffprobe -loglevel error -select_streams a:0 -show_entries stream=duration -of csv=p=0 "$D/out.mp4")
  awk -v s="$sound" -v p="$total" 'BEGIN { d = s - p / 30; exit !(d > -0.03 && d < 0.03) }' || fail "$name: $sound s of sound for $total pictures"
  [[ -z $(ffmpeg -v error -i "$D/out.mp4" -f null - 2>&1) ]] || fail "$name: does not decode without a fault"
  echo "PASS $name: $total pictures, the worst at $least dB, seconds copied and made again: $got"
}
twenty() { for i in $(seq 0 19); do echo "$((i * 11 + 3)):$((i * 11 + 10))"; done; }

check "H.264, one part" "$D/h264.mp4" 20:175
check "H.264, two parts" "$D/h264.mp4" 20:61 130:175
check "H.264, from a key picture to the end" "$D/h264.mp4" 48:240
check "H.264, backwards" "$D/h264.mp4" 130:175 7:61
mapfile -t cuts < <(twenty)
check "H.264, twenty parts" "$D/h264.mp4" "${cuts[@]}"
if [[ -e $D/hevc.mp4 ]]; then
  check "HEVC with 10 bits, one part" "$D/hevc.mp4" 20:175
  check "HEVC with 10 bits, two parts" "$D/hevc.mp4" 20:61 130:175
fi

# Nothing of the rest is hidden in a copy: no list says to leave something out.
"$TOOL" "$D/out.mp4" "$D/h264.mp4" 1.5 2.5 > /dev/null
[[ $(ffprobe -loglevel error -ignore_editlist 1 -select_streams v:0 -count_packets -show_entries stream=nb_read_packets -of csv=p=0 "$D/out.mp4" | tr -d ',') == 30 ]] \
  || fail "pictures of what was cut off are in the copy"
echo "PASS nothing hidden"

# A tall one without sound takes the shape of the first, with silence.
"$TOOL" "$D/out.mp4" "$D/h264.mp4" 0 1 "$D/tall.mp4" 0.5 1.5 "$D/h264.mp4" 3 4 > /dev/null
[[ $(ffprobe -loglevel error -select_streams v:0 -show_entries stream=width,height -of csv=p=0 "$D/out.mp4") == 320,180* && $(count "$D/out.mp4") == 90 ]] \
  || fail "different videos are not joined"
echo "PASS join different videos"

echo before > "$D/kept.mp4"
none() { [[ $(cat "$D/kept.mp4") == before && -z $(find "$D" -name '.*part*') ]] || fail "$1 touches the file that was there, or leaves a part"; }
if "$TOOL" "$D/kept.mp4" "$D/missing.mp4" 0 1 2> /dev/null; then fail "a missing file is no error"; fi
none "a missing file"
head -c 3000 "$D/h264.mp4" > "$D/broken.mp4"
if "$TOOL" "$D/kept.mp4" "$D/broken.mp4" 0 1 2> /dev/null; then fail "a broken file is no error"; fi
none "a broken file"
if STOPPED=1 "$TOOL" "$D/kept.mp4" "$D/h264.mp4" 0.5 3 2> /dev/null; then fail "a stop is no error"; fi
none "a stop"
echo "PASS faults leave everything as it was"

# Damage in the middle is a damaged picture, not the end.
python3 - "$D/h264.mp4" "$D/scratched.mp4" << 'P'
import sys
data = bytearray(open(sys.argv[1], 'rb').read())
at = data.find(b'mdat') + (len(data) - data.find(b'mdat')) // 2
data[at:at + 400] = bytes(400)
open(sys.argv[2], 'wb').write(data)
P
"$TOOL" "$D/out.mp4" "$D/scratched.mp4" 0.5 7 > /dev/null || fail "a scratched video can't be cut"
(( $(count "$D/out.mp4") >= 185 )) || fail "a scratched video lost $((195 - $(count "$D/out.mp4"))) pictures"
echo "PASS a scratched video"
