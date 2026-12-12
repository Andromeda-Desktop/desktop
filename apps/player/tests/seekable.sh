#!/usr/bin/env bash
set -euo pipefail
dir=$(mktemp -d)
trap 'rm -rf "$dir"' EXIT
ffmpeg -loglevel error -f lavfi -i sine=frequency=440 -t 20 -c:a pcm_s16le "$dir/test.wav"
ANDROMEDA_PLAYER_MPV_OPTIONS=vo=null,ao=null,cache=no "$1" "$dir/test.wav" fd://0 < <(cat "$dir/test.wav")
