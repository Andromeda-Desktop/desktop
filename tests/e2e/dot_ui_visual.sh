#!/usr/bin/env bash
# Test-only branch: render the status pills and capture an opening, reversed and canceled Spaces swipe.
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/dot-ui-visual}
source "$(dirname "$0")/lib.sh"
export UNMAP="$ROOT/compositor/build-debug/tests/unmap-client"
boot_headless 1
cat >> "$RUNTIME/andromeda.toml" <<'CONFIG'

[overview]
style = "spaces"
[appearance]
glass_style = "liquid"
[animation]
enabled = true
[output.HEADLESS-1]
scale = 1.5
CONFIG
run "$ANDROMEDA" msg config-reload >/dev/null
cat >> "$RUNTIME/home/.config/andromeda/shell/config.toml" <<'CONFIG'

[bar.default]
position = "top"
islands = true
end = ["network", "volume", "battery", "control-center"]
CONFIG
magick -size 1280x720 gradient:'#dce5e2-#b3cecb' "$RUNTIME/bright.png"
magick -size 1280x720 gradient:'#152924-#193d34' "$RUNTIME/dark.png"

with_noctalia "$(cat <<'SCRIPT'
wait_for_bar() {
  "$ANDROMEDA" layers --json | jq -e 'any(.[]; ((.namespace // "") | startswith("noctalia-bar-")) and .mapped)' >/dev/null
}
WAIT_S=10 wait_for "the top bar did not map" wait_for_bar
for wall in dark bright; do
  "$NOCTALIA" msg wallpaper-set "$RUNTIME/$wall.png" >/dev/null
  settle_shell
  sleep 1
  grim -o HEADLESS-1 "$OUT/pills-$wall.png"
done
window_mapped() {
  "$ANDROMEDA" windows --json | jq -e --arg name "$1" 'any(.[]; .title == $name)' >/dev/null
}
FILL_COLOR=0xFFC83B3B "$UNMAP" visual-red 790 400 >"$OUT/client-red.log" 2>&1 &
WAIT_S=10 wait_for "the red test window did not map" window_mapped visual-red
"$ANDROMEDA" msg workspace-switch:2 >/dev/null
FILL_COLOR=0xFF3665D6 "$UNMAP" visual-blue 690 360 >"$OUT/client-blue.log" 2>&1 &
WAIT_S=10 wait_for "the blue test window did not map" window_mapped visual-blue
"$ANDROMEDA" msg workspace-switch:1 >/dev/null
settle_shell
shot() { grim -o HEADLESS-1 "$OUT/$1.png"; }
swipe() { "$ANDROMEDA" swipe-test "$@" --json | tee -a "$OUT/swipe.jsonl"; }
shot 00-rest
swipe begin 1000 4 >/dev/null
for i in {1..8}; do
  t=$((1000+i*50))
  swipe update "$t" 0 -25 >/dev/null
  sleep 0.12
  shot "01-open-$i"
done
swipe end 1450 0 | jq -e '.overview == true' >/dev/null
settle_shell
shot 02-settled
"$ANDROMEDA" msg overview-close >/dev/null
settle_shell
swipe begin 2000 4 >/dev/null
for i in {1..6}; do
  t=$((2000+i*50))
  dy=-25
  (( i < 4 )) || dy=25
  swipe update "$t" 0 "$dy" >/dev/null
  sleep 0.12
  shot "03-reverse-$i"
done
swipe end 2350 1 >/dev/null
settle_shell
shot 04-canceled
swipe update 2400 0 0 | jq -e '.overview == false' >/dev/null
SCRIPT
)"
echo "PASS: captured the running compositor, its status pills, and a committed and canceled overview swipe"
