#!/usr/bin/env bash
# An app window's dsk glass shape is drawn over the window's own below-placed subsurface, the way a video player's
# floating controls sit on its video: the client's main surface is transparent, a blue subsurface lies below it, and a
# white glass shape covers part of the window. Inside the shape the blue must turn white; outside it stays blue.
set -euo pipefail

readonly CLIENT="${ANDROMEDA_SUBSURFACE_CLIENT:-./build-debug/tests/subsurface-client}"
readonly CLIENT_LOG="$ANDROMEDA_RUNTIME_DIR/window-shape-glass.log"
readonly SCREENSHOT="$ANDROMEDA_RUNTIME_DIR/window-shape-glass.png"
readonly WINDOW_SHOT="$ANDROMEDA_RUNTIME_DIR/window-shape-glass-capture.png"

if [[ ! -x $CLIENT ]]; then
  echo "subsurface client not built at $CLIENT"
  exit 1
fi

cat >> "$ANDROMEDA_CONFIG" <<EOF

[animation]
duration_ms = 1
curve = "linear"

[colors]
backdrop = "#00FF00FF"

[appearance]
border_width = 0
outer_border_width = 0
corner_radius = 0
EOF
"$ANDROMEDA" msg config-reload > /dev/null

CHILD_BELOW=1 DSK_SHAPE="100 100 200 100 1 1 1 1" "$CLIENT" "window-shape-glass" > "$CLIENT_LOG" 2>&1 &

for _ in $(seq 60); do
  grep -q '^mapped$' "$CLIENT_LOG" && break
  sleep 0.05
done
if ! grep -q '^mapped$' "$CLIENT_LOG"; then
  echo "subsurface client never mapped: $(cat "$CLIENT_LOG")"
  exit 1
fi

window_box() {
  "$ANDROMEDA" windows --json | jq -r '.[] | select(.title == "window-shape-glass") | "\(.x) \(.y)"'
}
box=
for _ in $(seq 60); do
  box=$(window_box)
  [[ -n $box ]] && break
  sleep 0.1
done
if [[ -z $box ]]; then
  echo "window-shape-glass never appeared in the window list"
  exit 1
fi
"$ANDROMEDA" settle
read -r win_x win_y <<< "$(window_box)"
grim "$SCREENSHOT"

sample_in() {
  magick "$1" -crop "1x1+$2+$3" -format '%[fx:round(255*mean.r)] %[fx:round(255*mean.g)] %[fx:round(255*mean.b)]' info:
}
sample() { sample_in "$SCREENSHOT" "$1" "$2"; }

read -r in_r in_g in_b <<< "$(sample $((win_x + 200)) $((win_y + 150)))"
if (( in_r < 180 || in_g < 180 )); then
  echo "glass shape missing over the window's subsurface: rgb=$in_r,$in_g,$in_b at the shape centre"
  exit 1
fi
read -r out_r out_g out_b <<< "$(sample $((win_x + 50)) $((win_y + 300)))"
if (( out_b < 200 || out_r > 60 )); then
  echo "subsurface missing outside the glass shape: rgb=$out_r,$out_g,$out_b"
  exit 1
fi

# A window capture (screen share, thumbnails) shows the window as the screen does, glass included.
window_id=$("$ANDROMEDA" windows --json | jq -r '.[] | select(.title == "window-shape-glass") | .id')
grim -T "$window_id" "$WINDOW_SHOT"
read -r cap_r cap_g cap_b <<< "$(sample_in "$WINDOW_SHOT" 200 150)"
if (( cap_r < 180 || cap_g < 180 )); then
  echo "glass shape missing from the window capture: rgb=$cap_r,$cap_g,$cap_b at the shape centre"
  exit 1
fi

echo "window glass shape drawn over its subsurface: inside rgb=$in_r,$in_g,$in_b, outside rgb=$out_r,$out_g,$out_b, capture rgb=$cap_r,$cap_g,$cap_b"
