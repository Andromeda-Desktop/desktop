#!/usr/bin/env bash
set -euo pipefail
repo=${1:?exact checkout}; output=${2:?private directory}
mkdir -p "$output"
pkg-config --exists glycin-2 gio-2.0 || { echo "Glycin development package unavailable"; exit 77; }
timeout 60s g++ -std=c++23 -O2 -Wall -Wextra "$repo/libdesk-ui/tests/raw_stride_proof/glycin_stride_probe.cpp" -o "$output/glycin_stride_probe" $(pkg-config --cflags --libs glycin-2 gio-2.0)
command -v ffmpeg >/dev/null || { echo "Fixture encoder unavailable: ffmpeg"; exit 77; }
# Synthetic assets only. Never disable Glycin's normal sandbox to make a result pass.
python3 - "$output" <<'PY'
import pathlib,sys
d=pathlib.Path(sys.argv[1])
for w,h in [(1920,1080),(1921,1081),(3841,2161)]:
 p=d/f"fixture-{w}x{h}.ppm"
 row=bytes(v for x in range(w) for v in (x%256,(x*3)%256,(x*7)%256))
 with p.open("wb") as f:
  f.write(f"P6\n{w} {h}\n255\n".encode())
  for y in range(h): f.write(row)
PY
for p in "$output"/*.ppm; do
 base="$p"; echo "ENCODE synthetic fixture $base"
 if ! timeout 20s ffmpeg -v error -nostdin -y -threads 1 -i "$p" -frames:v 1 -c:v png -threads 1 "$base.png"; then rm -f "$base.png"; echo "PNG encoder unavailable"; fi
 if ! timeout 20s ffmpeg -v error -nostdin -y -threads 1 -i "$p" -frames:v 1 -pix_fmt yuvj444p -c:v mjpeg -threads 1 "$base.jpg"; then rm -f "$base.jpg"; echo "JPEG encoder unavailable"; fi
 if ! timeout 35s ffmpeg -v error -nostdin -y -threads 1 -i "$p" -frames:v 1 -pix_fmt yuv444p -c:v libaom-av1 -cpu-used 8 -crf 40 -still-picture 1 -threads 1 "$base.avif"; then rm -f "$base.avif"; echo "AVIF encoder unavailable"; fi
 if command -v magick >/dev/null; then
  if ! MAGICK_THREAD_LIMIT=1 timeout 25s magick "$p" -quality 65 "$base.heic"; then rm -f "$base.heic"; echo "HEIC encoder unavailable"; fi
 fi
done
shopt -s nullglob
files=("$output"/*.ppm "$output"/*.png "$output"/*.jpg "$output"/*.avif "$output"/*.heic)
for scale in 8192 960; do
 echo "GLYCIN_RGBA_CONTRACT scale_limit=$scale"
 set +e
 timeout 90s "$output/glycin_stride_probe" "$scale" "${files[@]}"
 r=$?
 set -e
 echo "PROBE scale=$scale exit=$r"
 if [ "$r" -ne 0 ]; then echo "No usable decode or sandbox unavailable; do not bypass Glycin sandbox"; exit "$r"; fi
done
