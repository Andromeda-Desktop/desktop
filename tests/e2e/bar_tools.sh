#!/usr/bin/env bash
# The bar's tools (docs/design/rulebook/08-layout.md): the clipboard symbol answers a copy with a check and goes back,
# moving nothing beside it, and a file dropped on the Shelf symbol is held. Fails when either does not happen.
# Shots for the eye go to $OUT.
set -euo pipefail
OUT=$(realpath -m "${OUT:-$PWD/artifacts/bar-tools}")
source "$(dirname "$0")/lib.sh"
FILES=${FILES:-$ROOT/apps/files/build/andromeda-files}
POINTER=$ROOT/compositor/build-debug/tests/pointer-client
boot_headless 1
H=$RUNTIME/home
mkdir -p "$H/Docs"
echo one > "$H/Docs/one.txt"
export ANDROMEDA_LOG_LEVEL=debug H FILES POINTER
export STATE=$H/.local/state/andromeda/shell/shelf.json

with_noctalia '
  WAIT_S=8
  fail() { echo "FAIL: $*"; exit 1; }
  settle_shell
  stable_grim -g "800,0 480x48" "$OUT/rest.png"
  printf "a line worth keeping" | wl-copy
  ticked() { grim -g "800,0 480x48" "$OUT/tick.png"; ! cmp -s "$OUT/rest.png" "$OUT/tick.png"; }
  back() { grim -g "800,0 480x48" "$OUT/back.png"; cmp -s "$OUT/rest.png" "$OUT/back.png"; }
  poll_for 3 ticked || fail "a copy changed nothing in the bar"
  poll_for 6 back || fail "the bar did not go back to its rest after a copy"
  # The change stays inside one symbol.
  width=$(python3 -c "
import sys
from PIL import Image, ImageChops
a, b = (Image.open(p).convert(\"RGB\") for p in sys.argv[1:3])
box = ImageChops.difference(a, b).getbbox()
print(box[2] - box[0])" "$OUT/rest.png" "$OUT/tick.png")
  (( width <= 18 )) || fail "the check changed $width px of the bar"
  echo "PASS copy"
'

# The Shelf alone at the trailing end: its symbol is centred 24 px before the edge margin.
printf "\n[dock]\nenabled = false\n[bar.default]\nend = [\"shelf\"]\n" >> "$H/.config/andromeda/shell/config.toml"
with_noctalia '
  WAIT_S=8
  fail() { echo "FAIL: $*"; exit 1; }
  export DESK_FILES_GEOMETRY=1
  "$FILES" "$H/Docs" > "$OUT/files.log" 2>&1 &
  mapped() {
    "$ANDROMEDA" windows --json | jq -e "any(.. | objects; .app_id? == \"dev.andromeda.Files\" and .w > 0)" > /dev/null
  }
  wait_for "Files window did not map" mapped
  wait_for "Files did not list one.txt" grep -q "geometry item one.txt " "$OUT/files.log"
  settle_shell
  win=$("$ANDROMEDA" windows --json | jq -c "[.. | objects | select(.app_id? == \"dev.andromeda.Files\")][0]")
  read -r x y <<< "$(grep "geometry item one.txt " "$OUT/files.log" | tail -1 | awk "{print \$(NF-1), \$NF}")"
  x=$((x + $(jq .x <<< "$win"))); y=$((y + $(jq .y <<< "$win")))
  "$POINTER" 1280 720 move "$x" "$y" pause 450 press 272 move "$((x+6))" "$((y+6))" move "$((x+24))" "$((y+22))" \
      move 1100 200 pause 300 move 1246 26 pause 200 move 1248 24 pause 180 release 272
  held() { jq -e "(.held|length)==1 and (.held[0][0] | endswith(\"/one.txt\"))" "$STATE" > /dev/null; }
  wait_for "a file dropped on the bar Shelf was not held" held
  test -f "$H/Docs/one.txt" || fail "the drop moved the file"
  settle_shell
  stable_grim -g "800,0 480x48" "$OUT/held.png"
  echo "PASS drop"
'
