#!/usr/bin/env bash
# Expand the actual Shelf, browse beyond its quick list and drag to a GTK application.
set -euo pipefail
OUT=$(realpath -m "${OUT:-$PWD/artifacts/shelf-expanded-browse}")
source "$(dirname "$0")/lib.sh"
POINTER=$ROOT/compositor/build-debug/tests/pointer-client
TARGET=$ROOT/tests/e2e/dnd_app.py
boot_headless 1
H=$RUNTIME/home
STATE=$H/.local/state/andromeda/shell/shelf.json
mkdir -p "$H/Downloads/00-nested" "$(dirname "$STATE")"
printf 'XDG_DOWNLOAD_DIR="$HOME/Downloads"\n' > "$H/.config/user-dirs.dirs"
for n in $(seq -w 1 105); do
  printf 'download %s\n' "$n" > "$H/Downloads/archive-$n.txt"
done
# The searched row is deliberately outside the 100 newest quick results.
touch -d "2 days ago" "$H/Downloads/archive-105.txt"
printf "nested file\n" > "$H/Downloads/00-nested/nested-clip.txt"
printf "already parked\n" > "$H/held.txt"
jq -n --arg held "file://$H/held.txt" --argjson parked "$(date +%s)" \
   '{version:1, held:[[$held,$parked]], owned:[]}' > "$STATE"
export H STATE TARGET POINTER DESK_SHELF_GEOMETRY=1

with_noctalia '
  WAIT_S=10
  ptr() { "$POINTER" 1280 720 "$@" > /dev/null; }
  log=$OUT/noctalia.log
  fresh() { tail -n "+$since" "$log"; }
  reset_log() { since=$(($(wc -l < "$log") + 1)); }
  control() { awk -v key="$1" "\$1 == \"shelf\" && \$2 == \"control\" && \$3 == key { print \$4, \$5 }" "$log" | tail -1; }
  result() { fresh | awk -v key="$1" "\$1 == \"shelf\" && \$2 == \"result\" && \$3 == key { print \$4, \$5 }" | tail -1; }
  seen() { test -n "$(result "$1")"; }
  loaded() { fresh | grep -E "shelf results $1 $2 [0-9]+ [1-9][0-9]*$" >/dev/null; }
  shown() { [[ $("$NOCTALIA" msg panel-state) == shelf* ]]; }
  closed() { [[ $("$NOCTALIA" msg panel-state) == none ]]; }
  click() { ptr move "$1" "$2" click 272; }
  press_control() { local x y; read -r x y <<< "$(control "$1")"; click "$x" "$y"; }
  press_result() { local x y; read -r x y <<< "$(result "$1")"; reset_log; click "$x" "$y"; }
  target() { "$ANDROMEDA" windows --json | jq -ce "[.. | objects | select(.title? == \"shelf-browse-target\")][0]"; }
  no_files() {
    "$ANDROMEDA" windows --json | jq -e "all(.. | objects; .app_id? != \"dev.andromeda.Files\")" >/dev/null
  }
  held_unchanged() {
    jq -e --arg p "file://$H/held.txt" "(.held | length) == 1 and .held[0][0] == \$p and (.owned | length) == 0" "$STATE" >/dev/null
  }
  wait_for_window() {
    local w
    w=$(target)
    tx=$(( $(jq .x <<< "$w") + $(jq .w <<< "$w") - 32 ))
    ty=$(( $(jq .y <<< "$w") + $(jq .h <<< "$w") / 2 ))
  }
  drag_result() {
    local name=$1 expected=$2 x y
    read -r x y <<< "$(result "$name")"
    ptr move "$x" "$y" press 272 move "$((x+24))" "$((y+12))" pause 250 move "$tx" "$ty" \
        pause 180 move "$((tx+1))" "$ty" pause 200 release 272
    wait_for "GTK did not receive $expected" grep -Fxq "dropped file://$H/Downloads/$expected" "$OUT/target.log"
    wait_for "Shelf did not close after drag" closed
    test -f "$H/Downloads/$expected"
    held_unchanged
    no_files
  }
  enter_shelf() {
    ptr mod logo tap 52 mod none
    wait_for "Super+. did not open Shelf" shown
    settle_shell
    press_control downloads
    settle_shell
  }
  tail -f /dev/null | "$POINTER" 1280 720 keyboard-only mod none hold > /dev/null &
  GDK_BACKEND=wayland python3 -I "$TARGET" shelf-browse-target "$H/held.txt" > "$OUT/target.log" 2>&1 &
  wait_for "GTK target not mapped" target
  settle_shell
  wait_for_window

  reset_log
  enter_shelf
  wait_for "Compact Downloads not limited to 100" loaded compact 100
  compact_height=$(fresh | awk "\$1 == \"shelf\" && \$2 == \"results\" && \$3 == \"compact\" && \$4 == 100 {print \$5}" | tail -1)
  reset_log
  press_control expand
  wait_for "Browse did not show all 106 Downloads entries" loaded expanded 106
  settle_shell
  expanded_height=$(fresh | awk "\$1 == \"shelf\" && \$2 == \"results\" && \$3 == \"expanded\" && \$4 == 106 {print \$5}" | tail -1)
  (( expanded_height > compact_height && expanded_height <= 720 ))
  no_files
  grim "$OUT/expanded.png"

  # The first Escape returns to compact without closing; the second dismisses the panel.
  reset_log
  ptr tap 1
  wait_for "Escape did not return to compact Shelf" loaded compact 100
  shown
  ptr tap 1
  wait_for "Second Escape did not close Shelf" closed

  reset_log
  enter_shelf
  press_control expand
  wait_for "Nested Downloads folder not shown" seen 00-nested
  # Folder navigation, not the normal file opener.
  press_result 00-nested
  wait_for "Nested file not visible inside Shelf" seen nested-clip.txt
  no_files
  drag_result nested-clip.txt 00-nested/nested-clip.txt

  reset_log
  enter_shelf
  press_control expand
  wait_for "Browse did not restore nested location" seen nested-clip.txt
  reset_log
  ptr mod alt tap 103 mod none
  wait_for "Alt+Up did not return to Downloads" loaded expanded 106
  reset_log
  ptr mod control tap 33 mod none tap 2 tap 11 tap 6
  wait_for "Expanded folder search did not find the older file" seen archive-105.txt
  wait_for "Expanded search did not filter to one file" loaded expanded 1
  drag_result archive-105.txt archive-105.txt
'
echo "PASS expanded Shelf browses and drags without launching Files"
