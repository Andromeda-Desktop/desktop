#!/usr/bin/env bash
# input.accessibility.hover_click: the ring shows nothing before a rest, the accent while it counts, and goes after the
# click.
# harness: keyboard=none
set -euo pipefail

source "$(dirname "$ANDROMEDA_HARNESS_LIB")/hover_click.sh"

readonly BEFORE="$ANDROMEDA_RUNTIME_DIR/hover-before.png"
readonly DURING="$ANDROMEDA_RUNTIME_DIR/hover-during.png"

"$DESKTOP" settings-set appearance.accent "#ff0000ff"
setting hover_click_delay 3000
setting hover_click true
await_state 1 0 0 0 "turned on"
ring_red() { "$ANDROMEDA_PIXEL_PROBE" "$1" count 'r > 0.8 && g < 0.2 && b < 0.2' 48x48+616+336; }
pointer_hold 1280 720 move 100 100 -- move 640 360 mark ring hold
"$ANDROMEDA" settle
grim "$BEFORE"
if (($(ring_red "$BEFORE") != 0)); then
  echo "red in the ring's place before any rest"
  exit 1
fi
pointer_step ring
red=0
for _ in $(seq 100); do
  grim "$DURING"
  red=$(ring_red "$DURING")
  ((red > 40)) && break
  sleep 0.05
done
if ((red <= 40)); then
  echo "no accent ring around a resting pointer ($red red pixels)"
  exit 1
fi
await_buttons "${BTN_LEFT}p ${BTN_LEFT}r " "a rest with a ring"
for _ in $(seq 60); do
  grim "$DURING"
  (($(ring_red "$DURING") == 0)) && break
  sleep 0.05
done
if (($(ring_red "$DURING") != 0)); then
  echo "the ring stayed after its click"
  exit 1
fi
pointer_release
echo "the ring fills while the pointer rests and goes after the click"
