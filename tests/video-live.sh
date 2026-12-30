#!/usr/bin/env bash
# Lost video frames in a real running session (the test laptop), before a release: mpv plays a 60 fps video through
# every output it has, and none may drop frames. A headless output reports no refresh, so no check on GitHub sees this.
# Runs inside the user's session with the screen on and no other work. Needs mpv, ffmpeg and python3.
# Usage: tests/video-live.sh          exits 1 when an output drops more than LIMIT frames
#   SECONDS_PER=15 RUNS=3 LIMIT=2 OUTPUTS="gpu-next gpu dmabuf-wayland" SIZES="window full"
set -euo pipefail
SECONDS_PER=${SECONDS_PER:-15} RUNS=${RUNS:-3} LIMIT=${LIMIT:-2}
OUTPUTS=${OUTPUTS:-gpu-next gpu dmabuf-wayland} SIZES=${SIZES:-window full}
export XDG_RUNTIME_DIR=${XDG_RUNTIME_DIR:-/run/user/$(id -u)} WAYLAND_DISPLAY=${WAYLAND_DISPLAY:-wayland-0}
for tool in mpv ffmpeg python3; do command -v "$tool" > /dev/null || { echo "missing $tool" >&2; exit 2; }; done
grep -qx On /sys/class/drm/card*-*/dpms || { echo "no screen is on" >&2; exit 2; }

dir=$(mktemp -d "$XDG_RUNTIME_DIR/video-live.XXXXXX") player=
trap '[[ -z $player ]] || kill "$player" 2> /dev/null || true; rm -rf "$dir"' EXIT
# Longer than one run: mpv's count of dropped frames starts again at 0 when the video does.
ffmpeg -v error -f lavfi -i "testsrc2=size=1280x720:rate=60:duration=$((SECONDS_PER + 15))" -c:v libx264 -preset ultrafast "$dir/video.mkv"

drops() {
  python3 -I - "$dir/mpv.sock" << 'PY'
import json, socket, sys
with socket.socket(socket.AF_UNIX) as s:
    s.settimeout(3)
    s.connect(sys.argv[1])
    s.sendall(b'{"command": ["get_property", "frame-drop-count"], "request_id": 7}\n')
    for line in s.makefile():
        reply = json.loads(line)
        if reply.get("request_id") == 7:
            print(reply["data"])
            break
PY
}

failed=0
for output in $OUTPUTS; do
  for size in $SIZES; do
    for run in $(seq "$RUNS"); do
      args=(--no-config --no-audio --hwdec=no --vo="$output" --input-ipc-server="$dir/mpv.sock")
      [[ $size != full ]] || args+=(--fullscreen)
      mpv "${args[@]}" "$dir/video.mkv" > "$dir/mpv.log" 2>&1 &
      player=$!
      sleep 5
      before=$(drops)
      sleep "$SECONDS_PER"
      lost=$(($(drops) - before))
      kill "$player"
      wait "$player" 2> /dev/null || true
      player=
      echo "$output $size run $run: $lost of $((SECONDS_PER * 60)) frames dropped"
      ((lost <= LIMIT)) || failed=1
    done
  done
done
exit "$failed"
