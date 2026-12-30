#!/usr/bin/env bash
# A wallpaper that keeps moving costs one frame of the screen for each of its own: the glass of one bar and the ink of a
# bare one are measured in those frames and ask for none. Once it rests, both follow its last frame.
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"

readonly STEPS=60

cat >> "$ANDROMEDA_CONFIG" <<'CONFIG'

[animation]
enabled = false
[appearance.blur]
enabled = true
CONFIG
"$ANDROMEDA" msg config-reload > /dev/null

# client <name> <height>: a layer surface that takes commands; 0 is the wallpaper
client() {
  mkfifo "$ANDROMEDA_RUNTIME_DIR/$1.fifo"
  exec {fd}<> "$ANDROMEDA_RUNTIME_DIR/$1.fifo"
  env LAYER_CONTROL=1 LAYER_DSK_VERSION=25 "$ANDROMEDA_LAYER_CLIENT" HEADLESS-1 "$2" \
    <&"$fd" > "$ANDROMEDA_RUNTIME_DIR/$1.log" 2>&1 &
  await_lines "$ANDROMEDA_RUNTIME_DIR/$1.log" ready 1
}
# tell <fd> <name> <action> <label> [arguments]
tell() {
  local fd=$1 name=$2 action=$3 label=$4
  shift 4
  printf '%s %s %s\n' "$action" "$label" "$*" >&"$fd"
  await_lines "$ANDROMEDA_RUNTIME_DIR/$name.log" "done $label" 1 0.005
}
client wallpaper 0
readonly WALLPAPER=$fd
tell "$WALLPAPER" wallpaper color start FF202020
client glass 100
readonly GLASS=$fd
tell "$GLASS" glass color clear 00000000
tell "$GLASS" glass blur-region area 100 20 300 60
tell "$GLASS" glass dsk-set liquid 6 1 1 0 0
tell "$GLASS" glass dsk-set light-tint 8 1 1 1 0.5
client bare 100
readonly BARE=$fd
tell "$BARE" bare color clear 00000000
tell "$BARE" bare dsk-probe on 1
await_lines "$ANDROMEDA_RUNTIME_DIR/glass.log" dsk-density 1
await_lines "$ANDROMEDA_RUNTIME_DIR/bare.log" dsk-luminance 1
"$ANDROMEDA" settle > /dev/null
sleep 0.3 # real time: a measurement is made at most once in 100 ms

commits() { "$ANDROMEDA" output-commits --json | jq -r '."HEADLESS-1" // .ok."HEADLESS-1"'; }
before=$(commits)
for i in $(seq "$STEPS"); do
  # A step too small to change the glass or the ink.
  tell "$WALLPAPER" wallpaper color "step$i." "FF$(((i % 2) ? 212121 : 202020))"
  sleep 0.03 # real time: a wallpaper of some 25 frames a second
done
drawn=$(($(commits) - before))
echo "$STEPS steps of the wallpaper drew $drawn frames"
((drawn >= STEPS && drawn <= STEPS + 5)) || exit 1

tell "$WALLPAPER" wallpaper color last FFFFFFFF
latest() { grep "^$2 " "$ANDROMEDA_RUNTIME_DIR/$1.log" | tail -n 1 | cut -d ' ' -f 2; }
follows() {
  awk -v l="$(latest bare dsk-luminance)" -v d="$(latest glass dsk-density)" 'BEGIN { exit !(l > 0.9 && d < 0.9) }'
}
await_until 60 0.05 follows || {
  echo "after a white frame: luminance $(latest bare dsk-luminance), density $(latest glass dsk-density)"
  exit 1
}
