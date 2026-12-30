#!/usr/bin/env bash
# dsk_surface_v1.set_glass_mask_front (v35): what stands in front of a glass mask hides the glass by its alpha, on the
# pixels it covers and no others; a null buffer, and removing the mask, take it away.
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"

readonly LAYER_LOG="$ANDROMEDA_RUNTIME_DIR/glass-mask-front-layer.log"
readonly SHOTS="$ANDROMEDA_RUNTIME_DIR"

cat >> "$ANDROMEDA_CONFIG" <<'CONFIG'

[animation]
enabled = false
[appearance]
# Half strength rounds away a step of 1/255 on the edge that full strength shows.
edge_reflection_strength = 1.0
[appearance.blur]
enabled = true
CONFIG
"$ANDROMEDA" msg config-reload > /dev/null

mkfifo "$ANDROMEDA_RUNTIME_DIR/layer.fifo"
env LAYER_CONTROL=1 LAYER_DSK_VERSION=37 "$ANDROMEDA_LAYER_CLIENT" HEADLESS-1 200 \
  < "$ANDROMEDA_RUNTIME_DIR/layer.fifo" > "$LAYER_LOG" 2>&1 &
exec {layer_fd}> "$ANDROMEDA_RUNTIME_DIR/layer.fifo"
await_lines "$LAYER_LOG" ready 1

layer_command() {
  local action=$1 label=$2
  shift 2
  printf '%s %s %s\n' "$action" "$label" "$*" >&"$layer_fd"
  await_lines "$LAYER_LOG" "done $label" 1
}
shot() {
  "$ANDROMEDA" settle > /dev/null
  grim -o HEADLESS-1 "$SHOTS/$1.png"
}
# Largest channel difference and count of differing pixels between two shots in a region.
differs() {
  "$ANDROMEDA_PIXEL_PROBE" "$SHOTS/$1.png" diff "$SHOTS/$2.png" "$3"
}
same() {
  local largest count
  read -r largest count < <(differs "$1" "$2" "$3")
  (( count == 0 )) || { echo "$1 and $2 differ in $3: by $largest on $count pixels"; exit 1; }
}
channels() {
  "$ANDROMEDA_PIXEL_PROBE" "$SHOTS/$1.png" pixel "$2" "$3"
}

# The mask box is 100..300 x 40..160; its front covers 100..200. Well inside the shape on each side of that line.
readonly LEFT=40x60+130+70 RIGHT=40x60+230+70 AROUND=400x30+0+165

layer_command color fill ffc00000
shot bare
layer_command dsk-glass-mask mask 100 40 200 120
shot glass
read -r largest count < <(differs bare glass "$LEFT")
(( largest >= 40 )) || { echo "the mask draws no glass to hide (difference $largest)"; exit 1; }

layer_command dsk-glass-front whole 255
shot whole
same whole bare "$LEFT"
same whole glass "$RIGHT"
same whole glass "$AROUND"

layer_command dsk-glass-front half 128
shot half
same half glass "$RIGHT"
same half glass "$AROUND"
read -r br bg bb < <(channels bare 150 100)
read -r gr gg gb < <(channels glass 150 100)
read -r hr hg hb < <(channels half 150 100)
halfway() {
  local off=$(( $1 - ($2 + $3) / 2 ))
  (( off >= -3 && off <= 3 ))
}
halfway "$hr" "$br" "$gr" && halfway "$hg" "$bg" "$gg" && halfway "$hb" "$bb" "$gb" \
  || { echo "half a front shows $hr $hg $hb between $br $bg $bb and $gr $gg $gb"; exit 1; }

# A shape drawn again in another frame can leave its rim 1/255 off.
nearly() {
  local largest count
  read -r largest count < <(differs "$1" "$2" "$3")
  (( largest <= 1 )) || { echo "$1 and $2 differ in $3: by $largest on $count pixels"; exit 1; }
}
layer_command dsk-glass-front none -1
shot none
nearly none glass 400x200+0+0

layer_command dsk-glass-front back 255
layer_command dsk-glass-mask removed 0 0 0 0
shot removed
same removed bare 400x200+0+0
layer_command dsk-glass-mask again 100 40 200 120
shot again
nearly again glass 400x200+0+0

# set_glass_mask_opacity: none, part and all of the glass. A shape redrawn over several frames can leave its rim
# 1/255 off, so from here on the glass is compared inside it.
layer_command dsk-glass-opacity gone 0
shot gone
same gone bare 400x200+0+0
layer_command dsk-glass-opacity faint 50
shot faint
for side in "$LEFT" "$RIGHT"; do
  read -r largest count < <(differs faint bare "$side")
  (( count > 0 )) || { echo "half the glass draws nothing in $side"; exit 1; }
  read -r largest count < <(differs faint glass "$side")
  (( count > 0 )) || { echo "half the glass draws all of it in $side"; exit 1; }
done
layer_command dsk-glass-opacity full 100
shot full
same full glass "$LEFT"
same full glass "$RIGHT"

# With animations on, a front removed from a shown mask fades out: just after the removal it still hides glass.
layer_command dsk-glass-front covered 255
shot covered
same covered bare "$LEFT"
sed -i 's/^enabled = false$/speed = 0.5/' "$ANDROMEDA_CONFIG"
"$ANDROMEDA" msg config-reload > /dev/null
layer_command dsk-glass-front leaving -1
grim -o HEADLESS-1 "$SHOTS/leaving.png"
read -r largest count < <(differs leaving glass "$LEFT")
(( count > 0 )) || { echo "a removed front is gone at once"; exit 1; }
shot left
same left glass "$LEFT"

# One added to a shown mask fades in the same way.
layer_command dsk-glass-front returning 255
grim -o HEADLESS-1 "$SHOTS/returning.png"
read -r largest count < <(differs returning bare "$LEFT")
(( count > 0 )) || { echo "a front added to a shown mask is there at once"; exit 1; }
shot returned
same returned bare "$LEFT"

# With reduced motion both switch at once.
sed -i 's/^\[appearance\]$/&\nreduce_motion = true/' "$ANDROMEDA_CONFIG"
"$ANDROMEDA" msg config-reload > /dev/null
layer_command dsk-glass-front calm -1
grim -o HEADLESS-1 "$SHOTS/calm.png"
same calm glass "$LEFT"
layer_command dsk-glass-front calmback 255
grim -o HEADLESS-1 "$SHOTS/calmback.png"
same calmback bare "$LEFT"
