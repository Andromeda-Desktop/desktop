#!/usr/bin/env bash
# A Files drag parks on the real layer, survives a shell restart, and leaves only for a completed GTK drop.
# Use a matched pair: NOCTALIA must be the andromeda-shell in the compositor build's configured bindir.
# A --trust-binary development grant alone cannot receive desktop drag metadata.
set -euo pipefail
OUT=$(realpath -m "${OUT:-$PWD/artifacts/files-shelf}")
source "$(dirname "$0")/lib.sh"
FILES=${FILES:-$ROOT/apps/files/build/andromeda-files}
POINTER=$ROOT/compositor/build-debug/tests/pointer-client
TARGET=$ROOT/tests/e2e/dnd_app.py
boot_headless 1
printf '\n[accessibility]\nui_scale = 1.0\n' >> "$RUNTIME/home/.config/andromeda/shell/config.toml"
H=$RUNTIME/home
mkdir -p "$H/Docs"
for name in one two three; do echo "$name" > "$H/Docs/$name.txt"; done
printf '\n[dock]\nenabled = false\n' >> "$H/.config/andromeda/shell/config.toml"
export ANDROMEDA_LOG_LEVEL=debug DESK_SHELF_GEOMETRY=1 H FILES POINTER TARGET
export STATE=$H/.local/state/andromeda/shell/shelf.json

with_noctalia '
  set -euo pipefail
  WAIT_S=8
  fail() { echo "FAIL: $1"; "$ANDROMEDA" layers --json; "$NOCTALIA" msg panel-state || true; if test -f "$STATE"; then cat "$STATE"; fi; }
  export DESK_FILES_GEOMETRY=1
  "$FILES" "$H/Docs" > "$OUT/files.log" 2>&1 &
  mapped() {
    "$ANDROMEDA" windows --json | jq -e "any(.. | objects; .app_id? == \"dev.andromeda.Files\" and .w > 0)" > /dev/null
  }
  wait_for "Files window did not map" mapped
  wait_for "Files did not list one.txt" grep -q "geometry item one.txt " "$OUT/files.log"
  settle_shell
  park() {
    local name=$1 count=$2 win x y
    win=$("$ANDROMEDA" windows --json | jq -c "[.. | objects | select(.app_id? == \"dev.andromeda.Files\")][0]")
    read -r x y <<< "$(grep "geometry item $name.txt " "$OUT/files.log" | tail -1 | awk "{print \$(NF-1), \$NF}")"
    x=$((x + $(jq .x <<< "$win"))); y=$((y + $(jq .y <<< "$win")))
    "$POINTER" 1280 720 move "$x" "$y" pause 450 press 272 move "$((x+6))" "$((y+6))" \
        move "$((x+24))" "$((y+22))" move 920 360 pause 450 move 1198 360 pause 300 move 1200 360 pause 180 release 272
    "$ANDROMEDA" layers --json > "$OUT/layers-$name.log"
    wait_for "drop did not persist $name.txt" jq -e "(.held|length)==$count and (.[\"held\"][0][0] | endswith(\"/$name.txt\"))" "$STATE"
    test -f "$H/Docs/$name.txt"
  }
  park one 1
  park two 2
  park three 3
  parked() { "$ANDROMEDA" layers --json | jq -e "any(.. | objects; .namespace? == \"andromeda-shelf\" and .mapped and (.w // .width) == 16)" >/dev/null; }
  wait_for "dock-off edge tab did not appear" parked
  grim "$OUT/pill.png"
  cp "$OUT/noctalia.log" "$OUT/first-shell.log"
'

with_noctalia '
  set -euo pipefail
  WAIT_S=8
  fail() { echo "FAIL: $1"; "$ANDROMEDA" layers --json; "$NOCTALIA" msg panel-state || true; if test -f "$STATE"; then cat "$STATE"; fi; }
  ptr() { "$POINTER" 1280 720 "$@" > /dev/null; }
  opened() { [[ $("$NOCTALIA" msg panel-state) == shelf* ]]; }
  closed() { [[ $("$NOCTALIA" msg panel-state) == none ]]; }
  pill() { "$ANDROMEDA" layers --json | jq -e "any(.. | objects; .namespace? == \"andromeda-shelf\" and .mapped and (.w // .width) == 64)" > /dev/null; }
  tab() { "$ANDROMEDA" layers --json | jq -e "any(.. | objects; .namespace? == \"andromeda-shelf\" and .mapped and (.w // .width) == 16)" > /dev/null; }
  open() {
    local n=$1 line count
    line=$(wc -l < "$OUT/noctalia.log")
    ptr mod logo tap 52 mod none
    wait_for "Super+. did not open Shelf" opened
    settle_shell
    geometry() { tail -n "+$((line+1))" "$OUT/noctalia.log" | grep -E "shelf geometry $n [0-9]+ [0-9]+" | tail -1; }
    wait_for "parked tray has wrong size ($n)" geometry
    read -r _ _ count sx sy <<< "$(geometry)"
    [[ "$count" == "$n" ]]
    read -r sx sy <<< "$(shelf_mapped_point "$OUT/noctalia.log" "$sx" "$sy")"
  }
  tail -f /dev/null | "$POINTER" 1280 720 keyboard-only mod none hold > /dev/null &
  wait_for "edge tab missing after restart" tab
  open 3
  grim "$OUT/restored.png"
  ptr tap 1
  wait_for "Escape did not close Shelf" closed
  rm "$H/Docs/two.txt"
  wait_for "deleted file still parked" jq -e "(.held|length)==2" "$STATE"
  open 2
  ptr tap 111
  wait_for "Delete did not remove the first tile" jq -e "(.held|length)==1 and (.held[0][0]|endswith(\"/one.txt\"))" "$STATE"
  ptr mod control tap 44 mod none
  wait_for "Undo did not restore exact order" jq -e "(.held|length)==2 and (.held[0][0]|endswith(\"/three.txt\"))" "$STATE"
  # Undo inserts three at the front but must preserve focus on one. Move left to remove three.
  ptr tap 105 tap 111
  wait_for "did not prepare last held file" jq -e "(.held|length)==1 and (.held[0][0]|endswith(\"/one.txt\"))" "$STATE"
  ptr tap 1
  wait_for "could not close before GTK" closed
  GDK_BACKEND=wayland python3 -I "$TARGET" shelf-target "$H/Docs/one.txt" --web-source > "$OUT/target.log" 2>&1 &
  target() { "$ANDROMEDA" windows --json | jq -ce "[.. | objects | select(.title? == \"shelf-target\")][0]"; }
  wait_for "GTK target missing" target
  settle_shell
  w=$(target)
  tx=$(( $(jq .x <<< "$w") + $(jq .w <<< "$w") - 32 ))
  ty=$(( $(jq .y <<< "$w") + $(jq .h <<< "$w") / 2 ))
  delivered() { [[ $(grep -c "^dropped file://.*/Docs/one.txt$" "$OUT/target.log") == "$1" ]]; }
  for mode in no-target alt none; do
    open 1
    if [[ $mode == no-target ]]; then
      ptr move "$sx" "$sy" press 272 move "$((sx+24))" "$((sy+12))" pause 450 release 272
    else
      ptr move "$sx" "$sy" press 272 move "$((sx+24))" "$((sy+12))" pause 250 move "$tx" "$ty" \
        mod "$mode" pause 180 move "$((tx+1))" "$ty" pause 200 release 272 mod none
    fi
    wait_for "the $mode drag did not finish" closed
    case $mode in
      no-target) delivered 0 ;;
      alt) wait_for "Alt did not deliver the URI" delivered 1 ;;
      none) wait_for "plain drop did not deliver the URI" delivered 2 ;;
    esac
    if [[ $mode != none ]]; then wait_for "the $mode drag removed the file" tab; fi
    test -f "$H/Docs/one.txt"
  done
  wait_for "successful drop left the file parked" jq -e "(.held|length)==0" "$STATE"
  grim "$OUT/completed.png"
  # The same target offers a web page URI plus text from its left half, like a browser link drag: it is held as a Link.
  wx=$(( $(jq .x <<< "$w") + $(jq .w <<< "$w") / 4 ))
  ptr move "$wx" "$ty" pause 200 press 272 move "$((wx+20))" "$ty" pause 250 move 920 360 pause 450 \
      move 1198 360 pause 300 move 1200 360 pause 180 release 272
  wait_for "web link drop did not persist a link" jq -e "(.held|length)==1 and (.held[0][0]|endswith(\".desktop\")) and (.owned|length)==1" "$STATE"
  grep -Fx "URL=https://example.com/" "$H/.local/share/andromeda/shelf/$(jq -r .owned[0][0] "$STATE")"

  # The parked edge indicator must be dismissible without consuming its file
  # or taking focus from the foreground app. A later drag brings it back.
  wait_for "edge tab missing after text drop" tab
  settle_shell
  # Dwell on the tab, then follow the pill as it slides out beside it (same centre as the tab, 8 px off the edge).
  peek=$("$ANDROMEDA" layers --json | jq -ce "[.[] | select(.namespace == \"andromeda-shelf\" and .mapped and .w == 16)][0]")
  peek_y=$(( $(jq .y <<< "$peek") + $(jq .h <<< "$peek") / 2 ))
  ptr move "$(( $(jq .x <<< "$peek") + 8 ))" "$peek_y" pause 400 move "$(( $(jq .x <<< "$peek") - 40 ))" "$peek_y"
  wait_for "hovering the edge tab did not slide the pill out" pill
  settle_shell
  edge=$("$ANDROMEDA" layers --json | jq -ce "[.[] | select(.namespace == \"andromeda-shelf\" and .mapped and .w == 64)][0]")
  edge_x=$(jq .x <<< "$edge")
  edge_y=$(jq .y <<< "$edge")
  hide_x=$((edge_x + 14))
  hide_y=$((edge_y + 14))
  body_x=$((edge_x + 32))
  body_y=$((edge_y + 38))
  held_before=$(jq -c .held "$STATE")
  foreground() { "$ANDROMEDA" windows --json | jq -ce "[.[] | select(.active and .title == \"shelf-target\")][0].id | select(length > 0)"; }
  foreground_before=$(foreground)
  grim "$OUT/edge-before-dismiss.png"
  # Releasing off the hide control must neither dismiss nor toggle the panel.
  ptr move "$hide_x" "$hide_y" press 272 move "$body_x" "$body_y" release 272
  pill
  closed
  ptr move "$hide_x" "$hide_y" click 272
  hidden() { "$ANDROMEDA" layers --json | jq -e "all(.[]; (.namespace != \"andromeda-shelf\" or (.mapped | not)))" > /dev/null; }
  wait_for "edge hide control left the pill visible" hidden
  closed
  [[ "$(foreground)" == "$foreground_before" ]]
  [[ "$(jq -c .held "$STATE")" == "$held_before" ]]
  grim "$OUT/edge-dismissed.png"
  open 1
  ptr tap 1
  wait_for "Escape did not dismiss the reopened Shelf panel" closed
  hidden

  # Approach and leave the edge during a different drag, but do not park it.
  ptr move "$wx" "$ty" pause 200 press 272 move "$((wx+20))" "$ty" pause 250 move 920 360 pause 450 \
      move 1198 360 pause 300 move 1200 360 pause 180 move 920 360 pause 450 release 272
  wait_for "a subsequent incoming drag did not restore the edge tab" tab
  [[ "$(jq -c .held "$STATE")" == "$held_before" ]]
  grim "$OUT/edge-restored.png"
'
echo "PASS Files Shelf"
