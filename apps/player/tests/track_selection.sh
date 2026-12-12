#!/usr/bin/env bash
set -euo pipefail
dir=$(mktemp -d)
trap 'rm -rf "$dir"' EXIT
printf '1\n00:00:00,000 --> 00:00:08,000\nEmbedded\n' > "$dir/source.srt"
printf '1\n00:00:00,000 --> 00:00:08,000\nExternal\n' > "$dir/custom.srt"
cat > "$dir/chapters.txt" <<'EOF'
;FFMETADATA1
[CHAPTER]
TIMEBASE=1/1000
START=0
END=4000
title=Intro
[CHAPTER]
TIMEBASE=1/1000
START=4000
END=8000
title=Second
EOF
ffmpeg -loglevel error -f lavfi -i sine=frequency=440 -f lavfi -i sine=frequency=220 -i "$dir/source.srt" \
  -f ffmetadata -i "$dir/chapters.txt" -f lavfi -i "color=red:s=160x90:r=2:d=4[first];color=blue:s=160x90:r=2:d=4[second];[first][second]concat=n=2:v=1:a=0" \
  -map_chapters 3 -map 0:a -map 1:a -map 2:s -map 4:v -t 8 -c:v ffv1 -c:a pcm_s16le -c:s srt "$dir/test.mkv"
ANDROMEDA_PLAYER_MPV_OPTIONS=vo=null,ao=null,sub-pos=92,cache=yes "$1" "$dir/test.mkv" "$dir/custom.srt"
