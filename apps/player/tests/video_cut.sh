#!/usr/bin/env bash
# video_cut.sh TOOL: parts of videos that ffmpeg makes here, joined by TOOL (video_cut_test). Fails when a copy misses a
# picture or has one too many, a picture is not the one of its time, the sound is not as long as the pictures or clicks at a
# join, a copy has more than what was asked for, a file that is damaged, missing or stopped leaves something behind, a turned
# or cropped picture is not the part it should be, or a turn alone makes pictures again.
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
if [[ -e $D/hevc.mp4 ]]; then
  "$TOOL" "$D/out.mp4" "$D/hevc.mp4" 0 1 "$D/tall.mp4" 0.5 1.5 > /dev/null || fail "HEVC and another video: not written"
  [[ $(count "$D/out.mp4") == 60 ]] || fail "HEVC and another video: $(count "$D/out.mp4") pictures, not 60"
fi
echo "PASS join different videos"

# Turned and cropped, as it is seen. NAME SOURCE VIEW SIZE COPIED FILTER: the copy is SIZE and like SOURCE through FILTER;
# COPIED is the least share of it that is not made again.
seen() {
  local least got size
  got=$(VIEWS=$3 "$TOOL" "$D/out.${EXT:-mp4}" "$2" 1.5 4.5) || fail "$1: not written"
  # What ffmpeg shows of it, with the turn that the file asks for.
  size=$(ffmpeg -hide_banner -nostdin -loglevel info -i "$D/out.${EXT:-mp4}" -frames:v 1 -vf showinfo -f null - 2>&1 | grep -oE ' s:[0-9]+x[0-9]+' | head -1 | cut -d: -f2)
  [[ $size == "$4" ]] || fail "$1: $size, not $4"
  least=$(ffmpeg -hide_banner -nostdin -nostats -i "$2" -i "$D/out.${EXT:-mp4}" \
    -filter_complex "[0:v]trim=start_frame=45:end_frame=135,$6,format=yuv420p,setsar=1,settb=1/30,setpts=N[old];[1:v]format=yuv420p,setsar=1,settb=1/30,setpts=N[new];[old][new]psnr" -f null - 2>&1 \
    | grep -oE 'min:[0-9.inf]+' | cut -d: -f2)
  [[ $least == inf ]] || awk -v db="$least" 'BEGIN { exit !(db > 33) }' || fail "$1: not the part it should be ($least dB)"
  [[ $(count "$D/out.${EXT:-mp4}") == 90 ]] || fail "$1: $(count "$D/out.${EXT:-mp4}") pictures, not 90"
  awk -v got="$got" -v want="$5" 'BEGIN { split(got, s, " "); exit !(s[1] / (s[1] + s[2]) >= want) }' || fail "$1: $got seconds copied and made again"
  echo "PASS $1: $size, the worst at $least dB, seconds copied and made again: $got"
}
ff -display_rotation 270 -i "$D/h264.mp4" -c copy "$D/phone.mp4" # held upright: a player turns it clockwise
seen "turned right" "$D/h264.mp4" 1:0:0:1:1 180x320 0.5 "transpose=clock"
seen "turned over" "$D/h264.mp4" 2:0:0:1:1 320x180 0.5 "hflip,vflip"
seen "turned left" "$D/h264.mp4" 3:0:0:1:1 180x320 0.5 "transpose=cclock"
seen "a phone's video turned back" "$D/phone.mp4" 3:0:0:1:1 320x180 0.5 "transpose=cclock"
seen "a phone's video turned on" "$D/phone.mp4" 1:0:0:1:1 320x180 0.5 "transpose=clock"
seen "cropped" "$D/h264.mp4" 0:0.25:0.5:0.5:0.5 160x90 0 "crop=160:90:80:90"
seen "turned and cropped" "$D/h264.mp4" 1:0:0.25:0.5:0.5 90x160 0 "transpose=clock,crop=90:160:0:80"
seen "a phone's video cropped" "$D/phone.mp4" 0:0.5:0.125:0.5:0.25 90x80 0 "crop=90:80:90:40"
seen "a phone's video turned and cropped" "$D/phone.mp4" 1:0.125:0.5:0.25:0.5 80x90 0 "transpose=clock,crop=80:90:40:90"
EXT=mkv seen "turned for few players' notes" "$D/h264.mp4" 1:0:0:1:1 180x320 0 "transpose=clock"
if [[ -e $D/hevc.mp4 ]]; then
  seen "HEVC with 10 bits, turned" "$D/hevc.mp4" 1:0:0:1:1 180x320 0.5 "transpose=clock"
  seen "HEVC with 10 bits, cropped" "$D/hevc.mp4" 0:0.25:0.5:0.5:0.5 160x90 0 "crop=160:90:80:90"
fi
# Lines of two moments become one picture for one, wide pixels stay as wide as they were.
ff "${PICTURES[@]}" "${SOUND[@]}" -vf "tinterlace=interleave_top,fieldorder=tff,setsar=4/3,scale=320:180:interl=1" -r 15 -c:v libx264 -preset veryfast -flags +ildct+ilme -x264-params tff=1 -pix_fmt yuv420p -c:a aac "$D/lines.mp4"
VIEWS=1:0:0.25:1:0.5 "$TOOL" "$D/out.mp4" "$D/lines.mp4" 1 3 > /dev/null || fail "interlaced: not written"
[[ $(count "$D/out.mp4") == 30 ]] || fail "interlaced: $(count "$D/out.mp4") pictures, not 30"
[[ $(ffprobe -loglevel error -select_streams v:0 -show_entries stream=width,height,sample_aspect_ratio -of csv=p=0 "$D/out.mp4") == "180,160,3:4"* ]] || fail "interlaced: a wrong shape"
[[ $(ffprobe -loglevel error -select_streams v:0 -show_entries frame=interlaced_frame -of csv=p=0 "$D/out.mp4" | tr -d ',' | sort -u) == 0 ]] || fail "interlaced: still is"
echo "PASS interlaced, with wide pixels"
# The first part gives the shape, also where only one is turned.
VIEWS="1:0:0:1:1 0:0:0:1:1" "$TOOL" "$D/out.mp4" "$D/h264.mp4" 1 2 "$D/tall.mp4" 0.5 1.5 > /dev/null
least=$(ffmpeg -hide_banner -nostdin -nostats -i "$D/tall.mp4" -i "$D/out.mp4" \
  -filter_complex "[0:v]trim=start_frame=15:end_frame=45,settb=1/30,setpts=N[old];[1:v]trim=start_frame=30,setsar=1,settb=1/30,setpts=N[new];[old][new]psnr" -f null - 2>&1 | grep -oE 'min:[0-9.inf]+' | cut -d: -f2)
[[ $(count "$D/out.mp4") == 60 ]] && awk -v db="$least" 'BEGIN { exit !(db > 33) }' || fail "a tall video behind one turned upright: $least dB"
echo "PASS join with a turned one: the worst at $least dB"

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
