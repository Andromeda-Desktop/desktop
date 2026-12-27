#!/usr/bin/env bash
# lyrics_source.sh TEST: songs without words, with plain ones and with times in their tags.
set -euo pipefail
dir=$(mktemp -d)
trap 'rm -rf "$dir"' EXIT
make() { ffmpeg -nostdin -loglevel error -f lavfi -i anullsrc=r=8000:cl=mono -t 1 "${@:2}" "$dir/$1"; }
make bare.flac -metadata title=Bare
make plain.flac -metadata LYRICS=$'First line\nSecond line'
make timed.mp3 -metadata lyrics=$'[00:01.00]One\n[00:02.00]Two'
"$1" "$dir/bare.flac" "$dir/plain.flac" "$dir/timed.mp3"
