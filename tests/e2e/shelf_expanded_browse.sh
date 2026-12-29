#!/usr/bin/env bash
# Native Shelf: beyond the quick list, responsive grid, ranked cross-folder search, then direct GTK drops.
# The index and all file contents belong to the disposable compositor session.
set -euo pipefail
OUT=$(realpath -m "${OUT:-$PWD/artifacts/shelf-expanded-browse}")
source "$(dirname "$0")/lib.sh"
POINTER=$ROOT/compositor/build-debug/tests/pointer-client
TARGET=$ROOT/tests/e2e/dnd_app.py
INDEX=${INDEX:-$ROOT/indexer/build/andromeda-index}
INDEX_TIMEOUT_FIXTURE=$ROOT/tests/e2e/shelf_index_timeout.py
boot_headless 1
SCREEN_W=1280 SCREEN_H=720
if [[ ${SHELF_TEST_NARROW:-0} == 1 ]]; then
  SCREEN_W=350 SCREEN_H=650
  printf '\n[output.HEADLESS-1]\nmode = "%dx%d@60"\n' "$SCREEN_W" "$SCREEN_H" >> "$RUNTIME/andromeda.toml"
  run "$ANDROMEDA" msg config-reload > /dev/null
fi
H=$RUNTIME/home
printf '\n[accessibility]\nui_scale = 1.0\n' >> "$H/.config/andromeda/shell/config.toml"
STATE=$H/.local/state/andromeda/shell/shelf.json
# The classic look; shelf_boards.sh covers the glass boards. The sizes below are those of scale 1.
printf '\n[accessibility]\nui_scale = 1.0\n\n[shell.shelf]\ndesign = "classic"\n' >> "$H/.config/andromeda/shell/config.toml"
mkdir -p "$H/Downloads/00-nested" "$H/Documents" "$(dirname "$STATE")"
printf 'XDG_DOWNLOAD_DIR="$HOME/Downloads"\n' > "$H/.config/user-dirs.dirs"
for n in $(seq -w 1 105); do
  printf 'download %s\n' "$n" > "$H/Downloads/archive-$n.txt"
done
# The searched row is deliberately outside the 100 newest quick results.
touch -d "2 days ago" "$H/Downloads/archive-105.txt"
printf "nested file\n" > "$H/Downloads/00-nested/nested-clip.txt"
printf "same name in Downloads\n" > "$H/Downloads/invoice.txt"
printf "same name in Documents\n" > "$H/Documents/invoice.txt"
printf "index-only invoice phrase\n" > "$H/Documents/minutes.txt"
printf "already parked\n" > "$H/held.txt"
jq -n --arg held "file://$H/held.txt" --argjson parked "$(date +%s)" \
   '{version:1, output:"HEADLESS-1", right:true, position:0.5, held:[[$held,$parked]], owned:[]}' > "$STATE"
export H STATE TARGET POINTER INDEX INDEX_TIMEOUT_FIXTURE SCREEN_W SCREEN_H SHELF_TEST_NARROW SHELF_TEST_HEADER_ONLY SHELF_TEST_LOCAL_ONLY DESK_SHELF_GEOMETRY=1

with_noctalia '
  WAIT_S=10
  ptr() { "$POINTER" "$SCREEN_W" "$SCREEN_H" "$@" > /dev/null; }
  log=$OUT/noctalia.log
  fresh() { tail -n "+$since" "$log"; }
  reset_log() { since=$(($(wc -l < "$log") + 1)); }
  control() { awk -v key="$1" "\$1 == \"shelf\" && \$2 == \"control\" && \$3 == key { print \$4, \$5 }" "$log" | tail -1; }
  result() { fresh | awk -v key="$1" "\$1 == \"shelf\" && \$2 == \"result\" && \$3 == key { print \$4, \$5 }" | tail -1; }
  seen() { test -n "$(result "$1")"; }
  ranked() { fresh | awk -v key="file://$H/$1" "\$1 == \"shelf\" && \$2 == \"indexed\" && \$3 == key { print \$4, \$5, \$6 }" | tail -1; }
  indexed() { test -n "$(ranked "$1")"; }
  shelf_status() { fresh | grep -Fxq "shelf status $*"; }
  coords() { [[ -n $(control "$1") ]]; }
  query() { ptr mod control tap 33 tap 30 mod none "$@"; }
  INVOICE=(tap 23 tap 49 tap 47 tap 24 tap 23 tap 46 tap 18)
  NO_MATCH=(tap 44 tap 44 tap 44 tap 44 tap 44 tap 44)
  loaded() { fresh | grep -E "shelf results $1 $2 [0-9]+ [1-9][0-9]*$" >/dev/null; }
  shown() { [[ $("$NOCTALIA" msg panel-state) == shelf* ]]; }
  closed() { [[ $("$NOCTALIA" msg panel-state) == none ]]; }
  layer() {
    "$ANDROMEDA" layers --json | jq -cer "[.[] | select(.namespace == \"andromeda-panel\" and .mapped)] | last // empty"
  }
  point() {
    shelf_mapped_point "$log" "$1" "$2"
  }
  click() { ptr move "$1" "$2" click 272; }
  # The log holds where a target was at the last layout: true once two looks in a row agree.
  at_rest() { local was; was=$("$@"); settle_shell; sleep 0.1; [[ -n $was && $was == "$("$@")" ]]; }
  press_control() {
    local x y
    wait_for "The $1 button did not come to rest" at_rest control "$1"
    read -r x y <<< "$(control "$1")"
    read -r x y <<< "$(point "$x" "$y")"
    click "$x" "$y"
  }
  press_result() {
    local x y
    wait_for "$1 did not come to rest" at_rest result "$1"
    read -r x y <<< "$(result "$1")"
    read -r x y <<< "$(point "$x" "$y")"
    reset_log
    click "$x" "$y"
  }
  card() {
    local x y w h surface
    read -r x y w h <<< "$(awk "\$1 == \"shelf\" && \$2 == \"bounds\" {print \$3, \$4, \$5, \$6}" "$log" | tail -1)"
    surface=$(layer)
    printf "%d %d %d %d\n" "$((x + $(jq .x <<< "$surface")))" "$((y + $(jq .y <<< "$surface")))" "$w" "$h"
  }
  work_area_ok() {
    local left top view_w view_h ax ay aw ah sx sy fx fy
    read -r left top view_w view_h <<< "$("$ANDROMEDA" outputs --json | jq -re ".[] | select(.name == \"HEADLESS-1\") | .usable_area | [ .x, .y, .width, .height ] | @tsv")"
    read -r ax ay aw ah <<< "$(card)"
    read -r sx sy <<< "$(control search)"
    read -r sx sy <<< "$(point "$sx" "$sy")"
    read -r fx fy <<< "$(control open-files)"
    read -r fx fy <<< "$(point "$fx" "$fy")"
    (( ax >= left && ay >= top && ax + aw <= left + view_w && ay + ah <= top + view_h &&
       sy >= top + 10 && fy < top + view_h - 8 &&
       sx >= left && sx < left + view_w && fx >= left && fx < left + view_w ))
  }
  held_visible() { fresh | grep -Eq "^shelf tray-layout 1 1 "; }
  # Browse lists held items under the On Shelf place: a rail button, or the Places menu when narrow.
  on_shelf_reachable() { coords on-shelf || coords places; }
  target() { "$ANDROMEDA" windows --json | jq -ce "[.. | objects | select(.title? == \"shelf-browse-target\")][0]"; }
  tile104() { fresh | grep -Eq "^shelf tile [0-9.]+ 104\.0$"; }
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
    local name=$1 expected=$2 x y ax ay aw ah mark drag_pid
    if [[ $name == file://* ]]; then
      local rank
      wait_for "$name did not come to rest" at_rest ranked "${name#file://}"
      read -r rank x y <<< "$(ranked "${name#file://}")"
    else
      wait_for "$name did not come to rest" at_rest result "$name"
      read -r x y <<< "$(result "$name")"
    fi
    read -r x y <<< "$(point "$x" "$y")"
    # Always put the native GTK drop point behind the expanded Shelf; a regression cannot pass by missing the card.
    read -r ax ay aw ah <<< "$(card)"
    if (( tx <= ax || tx + 1 >= ax + aw || ty <= ay || ty >= ay + ah )); then
      echo "FAIL: GTK point $tx,$ty is not behind Shelf $ax,$ay ($aw x $ah)"; exit 1
    fi
    mark=$(($(wc -l < "$log") + 1))
    rm -f "$RUNTIME/shelf-outgoing"
    mkfifo "$RUNTIME/shelf-outgoing"
    exec 8<>"$RUNTIME/shelf-outgoing"
    "$POINTER" "$SCREEN_W" "$SCREEN_H" move "$x" "$y" pause 180 press 272 move "$((x+24))" "$((y+12))" \
        mark initiated hold move "$tx" "$ty" pause 350 move "$((tx+1))" "$ty" pause 250 release 272 \
        <&8 > "$OUT/outgoing-pointer.log" &
    drag_pid=$!
    outgoing_started() { tail -n "+$mark" "$log" | grep -Fxq "shelf outgoing-drag active"; }
    wait_for "compositor did not start the native Shelf drag" outgoing_started
    shown
    settle_shell
    printf "\n" >&8
    wait "$drag_pid"
    exec 8>&-
    wait_for "GTK did not receive $expected underneath Shelf" grep -Fxq "dropped file://$H/$expected" "$OUT/target.log"
    wait_for "Shelf did not close after drag" closed
    test -f "$H/$expected"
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
  header_search() {
    fresh | awk -v lo="$1" -v hi="$2" "
      \$1 == \"shelf\" && \$2 == \"search-pill\" {
        if (\$3 >= lo && \$3 <= hi && \$4 > 0 &&
            2 * \$5 >= \$4 - 1 && 2 * \$5 <= \$4 + 1 &&
            \$6 + \$3 <= \$8 && \$8 - \$6 - \$3 <= 20 &&
            \$7 >= \$9 - 1 && \$7 <= \$9 + 1) ok=1
      }
      END { exit !ok }
    "
  }
  # One directly owned job PID: the fixture cleanup can terminate it even if an input provider stops first.
  mkfifo "$RUNTIME/shelf-keyboard"
  exec 9<>"$RUNTIME/shelf-keyboard"
  "$POINTER" "$SCREEN_W" "$SCREEN_H" keyboard-only mod none hold <&9 > /dev/null &
  if [[ ${SHELF_TEST_NARROW:-0} == 1 || ${SHELF_TEST_HEADER_ONLY:-0} == 1 ]]; then
    reset_log
    enter_shelf
    wait_for "Compact Downloads not limited to 100" loaded compact 100
    if coords search; then echo "FAIL: expanded header present on compact Shelf"; exit 1; fi
    reset_log
    press_control expand
    wait_for "Expanded Shelf did not load Downloads" loaded expanded 107
    if [[ ${SHELF_TEST_NARROW:-0} == 1 ]]; then
      wait_for "Narrow Shelf did not hide the Places rail and reduce columns" \
        grep -E "shelf browser 3[0-9]{2} 0 0 2$" "$log"
      wait_for "Narrow fallback has no Places control" coords places
      wait_for "Narrow Search capsule did not shrink beside Collapse" header_search 124 231
    else
      wait_for "Normal Shelf did not show its Places rail and four columns" \
        grep -E "shelf browser 7[0-9]{2} 1 0 4$" "$log"
      wait_for "Search is not a 232 px capsule beside Collapse" header_search 230 234
    fi
    wait_for "Search capsule did not provide a usable text field" coords search
    wait_for "Shelf header or footer overlapped the real compositor work area" work_area_ok
    wait_for "Browse offers no way to the held files" on_shelf_reachable
    wait_for "Expanded tiles did not have the intended 104 px height" tile104
    settle_shell
    "$ANDROMEDA" layers --json > "$OUT/header-layers.json"
    "$ANDROMEDA" outputs --json > "$OUT/header-outputs.json"
    grim "$OUT/header-grid.png"
    press_control search
    reset_log
    ptr tap 2 tap 11 tap 6
    wait_for "Search capsule did not accept pointer-initiated typing" seen archive-105.txt
    settle_shell
    grim "$OUT/header-search.png"
    reset_log
    query tap 14
    wait_for "Ctrl+F could not refocus and clear Search" loaded expanded 107
    reset_log
    ptr tap 1
    wait_for "Escape did not restore compact Shelf" loaded compact 100
    no_files
    held_unchanged
    exit 0
  fi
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
  wait_for "Browse did not show all 107 Downloads entries" loaded expanded 107
  wait_for "Search is not a 232 px capsule beside Collapse" header_search 230 234
  wait_for "Expanded Shelf overlapped a bar or dock" work_area_ok
  wait_for "Browse has no On Shelf place" coords on-shelf
  wait_for "Expanded tiles did not have the intended 104 px height" tile104
  settle_shell
  expanded_height=$(fresh | awk "\$1 == \"shelf\" && \$2 == \"results\" && \$3 == \"expanded\" && \$4 == 107 {print \$5}" | tail -1)
  (( expanded_height >= compact_height && expanded_height <= 720 ))
  no_files
  grim "$OUT/expanded.png"
  reset_log
  press_control on-shelf
  wait_for "On Shelf did not show the held file" held_visible
  settle_shell
  grim "$OUT/on-shelf.png"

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
  settle_shell
  no_files
  drag_result nested-clip.txt Downloads/00-nested/nested-clip.txt

  reset_log
  enter_shelf
  press_control expand
  wait_for "Browse did not restore nested location" seen nested-clip.txt
  reset_log
  ptr mod alt tap 103 mod none
  wait_for "Alt+Up did not return to Downloads" loaded expanded 107
  reset_log
  ptr mod control tap 33 mod none tap 2 tap 11 tap 6
  wait_for "Expanded folder search did not find the older file" seen archive-105.txt
  wait_for "Expanded search did not filter to one file" loaded expanded 1
  drag_result archive-105.txt Downloads/archive-105.txt
  if [[ ${SHELF_TEST_LOCAL_ONLY:-0} == 1 ]]; then exit 0; fi

  # Actual per-user Search service; names first, same paths as Files, then content-only result.
  XDG_STATE_HOME="$H/.local/state" "$INDEX" serve "$HOME" > "$OUT/index.log" 2>&1 &
  index_pid=$!
  wait_for "Indexer did not start" test -S "$RUNTIME/andromeda-index.sock"
  # Ensure content extraction is ready before testing the UI; no canned socket and no whole-disk scan.
  python3 -I - "$RUNTIME/andromeda-index.sock" << "PY"
import socket, sys, time
deadline = time.monotonic() + 20
with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as conn:
    conn.settimeout(2)
    conn.connect(sys.argv[1])
    while time.monotonic() < deadline:
        conn.sendall(b"query 100 invoice\n")
        reply = b""
        while reply not in (b"\n",) and not reply.endswith(b"\n\n"):
            part = conn.recv(65536)
            if not part:
                raise RuntimeError("index connection closed")
            reply += part
        if any(b"/Documents/minutes.txt\t" in row and row.endswith(b"\tc") for row in reply.splitlines()):
            break
        time.sleep(0.10)
    else:
        raise RuntimeError("content-only hit was not indexed")
PY

  reset_log
  enter_shelf
  press_control expand
  wait_for "Expanded shelf did not reopen" loaded expanded 107
  wait_for "Expanded results are not a four-column grid beside Places"     grep -E "shelf browser 7[0-9]{2} 1 0 4$" "$log"
  wait_for "Expanded tiles did not use the compact 104 px height" grep -E "shelf tile [0-9.]+ 104\.0$" "$log"
  wait_for "Scope buttons did not lay out" coords scope-pc
  press_control search
  ptr "${INVOICE[@]}"
  wait_for "Local search did not limit to the one Downloads match" loaded expanded 1
  seen invoice.txt
  ! seen minutes.txt
  reset_log
  press_control scope-pc
  wait_for "This PC missed Downloads invoice" indexed Downloads/invoice.txt
  wait_for "This PC collapsed two same-named paths" indexed Documents/invoice.txt
  wait_for "This PC omitted the content-only hit" indexed Documents/minutes.txt
  read -r dw_rank dw_x dw_y <<< "$(ranked Downloads/invoice.txt)"
  read -r doc_rank doc_x doc_y <<< "$(ranked Documents/invoice.txt)"
  read -r content_rank ct_x ct_y <<< "$(ranked Documents/minutes.txt)"
  (( dw_rank < content_rank && doc_rank < content_rank && dw_x != doc_x && dw_y == doc_y ))
  no_files
  held_unchanged
  settle_shell
  grim "$OUT/indexed-grid.png"

  reset_log
  query "${NO_MATCH[@]}"
  wait_for "Online empty result was not distinguished from unavailable" shelf_status "No matches in indexed locations"
  ! indexed Documents/invoice.txt
  reset_log
  # Replace a pending edit rapidly. Only the final grid may reappear.
  query "${NO_MATCH[@]}" mod control tap 30 mod none "${INVOICE[@]}"
  wait_for "Replacing a pending query lost the fresh answer" indexed Documents/minutes.txt
  ! shelf_status "No matches in indexed locations"

  # Preserve an in-session search across collapse and re-expand.
  reset_log
  ptr tap 1
  wait_for "Indexed search did not collapse to compact" loaded compact 100
  press_control expand
  wait_for "Expansion lost the indexed query/scope" indexed Documents/invoice.txt
  drag_result file://Documents/invoice.txt Documents/invoice.txt

  reset_log
  enter_shelf
  press_control expand
  wait_for "New session did not reopen Browse" loaded expanded 107
  settle_shell
  reset_log
  press_control scope-pc
  kill "$index_pid"
  wait "$index_pid" || true
  query "${INVOICE[@]}"
  wait_for "Index offline was reported as no hits" shelf_status "Indexed search unavailable"
  ! shelf_status "No matches in indexed locations"
  ! indexed Documents/invoice.txt
  reset_log
  press_control scope-local
  wait_for "Index offline disabled local folder search" loaded expanded 1
  wait_for "Local search lost its Downloads match" seen invoice.txt
  # An ordinary request stays pending on a live socket. Retry must make a new
  # connection; a disconnect test alone cannot catch this queueing failure.
  rm -f "$RUNTIME/andromeda-index.sock"
  timeout 20s python3 "$INDEX_TIMEOUT_FIXTURE" "$RUNTIME/andromeda-index.sock" "$H/Documents/invoice.txt" &
  stalled_index_pid=$!
  wait_for "stalled index fixture did not listen" test -S "$RUNTIME/andromeda-index.sock"
  reset_log
  press_control scope-pc
  wait_for "stalled search never reached its deadline" shelf_status "Indexed search unavailable"
  wait_for "stalled search did not show Retry" coords retry-index
  reset_log
  press_control retry-index
  wait_for "Retry did not return a result over a fresh socket" indexed Documents/invoice.txt
  ! indexed Documents/minutes.txt
  kill "$stalled_index_pid" || true
  wait "$stalled_index_pid" || true
  echo "PASS Shelf index timeout recovers from a live but incomplete reply"
  no_files
  held_unchanged
'
echo "PASS expanded Shelf browses, searches and drags without launching Files"
