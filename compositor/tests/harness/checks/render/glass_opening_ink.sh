#!/usr/bin/env bash
# Menu glass chooses its ink as it opens, from what the client announced before its first commit: in light mode it is
# light only over a bright place, and dark over a dark or mixed one; in dark mode it is always dark, and smoky over a
# bright place. It stays so while it is open, and a surface that goes on with the glass of another one looks the same.
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"

readonly SHOT="$ANDROMEDA_RUNTIME_DIR/opening.png"
readonly MENU=4 CLIP=3 RADIUS=4 ROLE=18

cat >> "$ANDROMEDA_CONFIG" <<'CONFIG'

[animation]
enabled = false
[appearance]
scheme = "light"
[appearance.blur]
enabled = true
[colors]
backdrop = "#FFFFFFFF"
CONFIG
"$ANDROMEDA" msg config-reload > /dev/null
"$ANDROMEDA" settle

clients=()
trap 'kill "${clients[@]}" 2> /dev/null || true' EXIT

setting() {
  sed -i "s/^$1 = .*/$1 = \"$2\"/" "$ANDROMEDA_CONFIG"
  "$ANDROMEDA" msg config-reload > /dev/null
  "$ANDROMEDA" settle
}

announces() {
  log="$ANDROMEDA_RUNTIME_DIR/$1.log"
  rm -f "$ANDROMEDA_RUNTIME_DIR/$1.fifo"
  mkfifo "$ANDROMEDA_RUNTIME_DIR/$1.fifo"
  exec {commands}<> "$ANDROMEDA_RUNTIME_DIR/$1.fifo"
  env LAYER_CONTROL=1 LAYER_DSK_VERSION=33 LAYER_NAMESPACE="$1" LAYER_OPENING="$MENU 100 20 200 40" \
    "$ANDROMEDA_LAYER_CLIENT" HEADLESS-1 100 <&"$commands" > "$log" 2>&1 &
  client=$!
  clients+=("$client")
  await_lines "$log" ready 1
  await_lines "$log" "dsk-ink surface" 1
}
# On a busy machine the answer can miss its 50 ms; the glass then opens dark by design.
too_late() {
  grep 'opening glass at' "$ANDROMEDA_RUNTIME_DIR/compositor.log" | tail -1 | awk '{ exit !($(NF - 1) >= 50) }'
}
# opens <name> <ink> <lowest> <highest brightness of the glass>: leaves the surface open, its commands on $commands.
opens() {
  local name=$1 ink=$2 lo=$3 hi=$4
  for _ in 1 2 3; do
    announces "$name"
    layer color clear 00000000
    layer dsk-shape clip "$CLIP" 100 20 200 40
    layer dsk-shape radius "$RADIUS" 20 0 0 0
    layer dsk-shape menu "$ROLE" "$MENU" "$MENU" 0 0
    "$ANDROMEDA" settle
    if ! too_late; then
      break
    fi
    closes
  done
  await_lines "$log" "dsk-ink surface $ink" 1
  await_lines "$log" "dsk-ink shape $ink" 1
  draws "$name" "$lo" "$hi"
}
layer() {
  local action=$1 label=$2
  shift 2
  printf '%s %s %s\n' "$action" "$label" "$*" >&"$commands"
  await_lines "$log" "done $label" 1
}
draws() {
  local value
  "$ANDROMEDA" settle
  grim -o HEADLESS-1 "$SHOT"
  value=$("$ANDROMEDA_PIXEL_PROBE" "$SHOT" mean "80x16+110+32" | awk '{ print ($1 + $2 + $3) / 765 }')
  awk -v v="$value" -v lo="$2" -v hi="$3" 'BEGIN { exit !(v >= lo && v <= hi) }' || {
    echo "$1: the glass draws $value, want $2 to $3"
    exit 1
  }
  echo "$1: $value"
}
closes() {
  kill "$client"
  wait "$client" 2> /dev/null || true
  "$ANDROMEDA" settle
}
keeps() {
  if [[ $(grep -c '^dsk-ink shape' "$log") != 1 ]]; then
    echo "$1: the open menu changed its ink"
    grep '^dsk-ink' "$log"
    exit 1
  fi
}

opens light-over-white black 0.7 1.0
setting backdrop "#000000FF"
draws light-over-white-gone-black 0.35 1.0
keeps light-over-white
# The picture of a closing menu keeps the menu's ink over the same black place.
layer dsk-goes-on picture "$MENU" 100 20 200 40
await_lines "$log" "dsk-ink goes-on black" 1
closes

opens light-over-black white 0.02 0.4
setting backdrop "#FFFFFFFF"
draws light-over-black-gone-white 0.44 0.6
keeps light-over-black
closes

# A black square under the left half of the menu.
log="$ANDROMEDA_RUNTIME_DIR/square.log"
mkfifo "$ANDROMEDA_RUNTIME_DIR/square.fifo"
exec {commands}<> "$ANDROMEDA_RUNTIME_DIR/square.fifo"
env LAYER_CONTROL=1 "$ANDROMEDA_LAYER_CLIENT" HEADLESS-1 0 bottom-layer <&"$commands" > "$log" 2>&1 &
square=$!
clients+=("$square")
await_lines "$log" ready 1
layer color black FF000000
"$ANDROMEDA" settle
opens light-over-mixed white 0.0 0.6
closes

setting scheme dark
opens dark-over-mixed white 0.0 0.6
closes
kill "$square"
wait "$square" 2> /dev/null || true
"$ANDROMEDA" settle
opens dark-over-white white 0.2 0.42
closes
