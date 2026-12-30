#!/usr/bin/env bash
# sdr-pq-picture.sh FRAMES: what the compositor's renderer puts on a PQ output (FRAMES, built from
# compositor/andromedafx/tests/sdr_pq_frames.c), turned back into sRGB by the composer the shell uses. The compositor's
# test sdr-pq-picture runs it. Without a GPU it still compiles against both sides, then exits 77.
set -euo pipefail
root=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd -P)
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
read -ra cxx <<< "${CXX:-c++}"
"${cxx[@]}" -std=c++23 -I "$root" -I "$root/andromeda-ui/src" -o "$work/compose" \
  "$root/tests/sdr_pq_picture.cpp" "$root/andromeda-ui/src/render/core/picture_compose.cpp"
"$1" > "$work/frames"
"$work/compose" < "$work/frames"
