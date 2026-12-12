#!/usr/bin/env bash
set -euo pipefail
dir=$(mktemp -d)
trap 'rm -rf "$dir"' EXIT
printf '1\n00:00:00,000 --> 00:00:08,000\nEmbedded\n' > "$dir/source.srt"
printf '1\n00:00:00,000 --> 00:00:08,000\nExternal\n' > "$dir/custom.srt"
ffmpeg -loglevel error -f lavfi -i sine=frequency=440 -f lavfi -i sine=frequency=220 -i "$dir/source.srt" \
  -map 0:a -map 1:a -map 2:s -t 8 -c:a pcm_s16le -c:s srt "$dir/test.mkv"
ANDROMEDA_PLAYER_MPV_OPTIONS=vo=null,ao=null "$1" "$dir/test.mkv" "$dir/custom.srt"
