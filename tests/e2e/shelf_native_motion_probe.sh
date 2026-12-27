#!/usr/bin/env bash
# Test-only Shelf presentation trace. Run from any directory with the exact built repo
# selected as SHELF_TEST_ROOT. SHELF_TEST_REDUCE=1 runs the actual reduced-motion setting.
set -euo pipefail
SHELF_TEST_ROOT=${SHELF_TEST_ROOT:-$(pwd)}
cd "$SHELF_TEST_ROOT"
OUT=$(realpath -m "${OUT:-$PWD/artifacts/shelf-native-motion}")
source tests/e2e/lib.sh
POINTER=$ROOT/compositor/build-debug/tests/pointer-client
TARGET=$ROOT/tests/e2e/dnd_app.py
boot_headless 1
H=$RUNTIME/home
STATE=$H/.local/state/andromeda/shell/shelf.json
# The classic look; shelf_boards.sh covers the glass boards. The sizes below are those of scale 1.
printf '\n[accessibility]\nui_scale = 1.0\n\n[shell.shelf]\ndesign = "classic"\n' >> "$H/.config/andromeda/shell/config.toml"
BACKDROP=$H/backdrop.png
mkdir -p "$H/Downloads/browse-folder" "$H/Documents" "$(dirname "$STATE")"
printf 'XDG_DOWNLOAD_DIR="$HOME/Downloads"\n' > "$H/.config/user-dirs.dirs"
printf 'outgoing held original\n' > "$H/held.txt"
printf 'incoming original\n' > "$H/incoming.txt"
printf 'download\n' > "$H/Downloads/top-level.txt"
printf 'nested\n' > "$H/Downloads/browse-folder/motion-nested.txt"
jq -n --arg path "file://$H/held.txt" --argjson t "$(date +%s)" \
   '{version:1,output:"HEADLESS-1",right:true,position:0.5,held:[[$path,$t]],owned:[]}' > "$STATE"
reduce=false
[[ ${SHELF_TEST_REDUCE:-0} == 1 ]] && reduce=true
printf '\n[appearance]\nreduce_motion = %s\n' "$reduce" >> "$RUNTIME/andromeda.toml"
run "$ANDROMEDA" msg config-reload > /dev/null
python3 - "$BACKDROP" "${SHELF_TEST_BG:-colour}" <<'PY'
from PIL import Image,ImageDraw
import sys
name, mode = sys.argv[1:]
image=Image.new('RGB',(1280,720),'#e5e2d9' if mode=='light' else '#172447')
draw=ImageDraw.Draw(image)
a,b,c=('#f6f3eb','#bbbbd2','#d9ccc1') if mode=='light' else ('#335283','#9a526a','#337583')
draw.rectangle((0,0,480,720),fill=a)
draw.rectangle((480,0,880,720),fill=b)
draw.rectangle((880,0,1280,720),fill=c)
draw.ellipse((160,185,760,785),fill=c)
draw.ellipse((815,-55,1205,335),fill=a)
image.save(name)
PY
export H STATE TARGET POINTER BACKDROP DESK_SHELF_GEOMETRY=1 ANDROMEDA_LOG_LEVEL=debug
export SHELF_TEST_REDUCE=${SHELF_TEST_REDUCE:-0} SHELF_TEST_BG=${SHELF_TEST_BG:-colour}
export SHELF_TEST_REQUIRE_MORPH=${SHELF_TEST_REQUIRE_MORPH:-0}

with_noctalia '
  WAIT_S=12
  log=$OUT/noctalia.log
  fail() {
    echo "FAIL: $*"
    "$ANDROMEDA" layers --json
    "$ANDROMEDA" windows --json
    "$NOCTALIA" msg panel-state || true
    tail -n 33 "$log"
  }
  ms() { date +%s%3N; }
  ptr() { "$POINTER" 1280 720 "$@" > /dev/null; }
  item() { "$ANDROMEDA" windows --json | jq -ce "[.. | objects | select(.title? == \"shelf-motion-source\")][0] // empty"; }
  foreground() { item | jq -er "select(.active) | .id | select(length>0)"; }
  no_files() { "$ANDROMEDA" windows --json | jq -e "all(.. | objects; .app_id? != \"dev.andromeda.Files\")" >/dev/null; }
  shown() { [[ $("$NOCTALIA" msg panel-state) == shelf* ]]; }
  closed() { [[ $("$NOCTALIA" msg panel-state) == none ]]; }
  actual_layer() {
    "$ANDROMEDA" layers --json | jq -ce "[.[] |
      select(.mapped and (.namespace == \"andromeda-panel\" or .namespace == \"andromeda-attached-panel\"))] |
      max_by(.w * .h) // empty"
  }
  coords() {
    local key=$1 px py nx ny lx ly layer
    read -r px py <<< "$(awk -v k="$key" "\$1 == \"shelf\" && \$2 == \"control\" && \$3 == k {print \$4,\$5}" "$log" | tail -1)"
    read -r nx ny lx ly <<< "$(awk "\$1 == \"shelf\" && \$2 == \"origin\" {print \$3,\$4,\$5,\$6}" "$log" | tail -1)"
    layer=$(actual_layer)
    [[ -n ${px:-} && -n ${py:-} && -n ${ly:-} && -n $layer ]]
    printf "%d %d\n" "$((px+$(jq .x <<< "$layer")+lx-nx))" "$((py+$(jq .y <<< "$layer")+ly-ny))"
  }
  click_control() { local x y; read -r x y <<< "$(coords "$1")"; ptr move "$x" "$y" click 272; }
  current_results() {
    awk "\$1 == \"shelf\" && \$2 == \"results\" {print \$3, \$4}" "$log" | tail -1
  }
  state_is() { [[ $(current_results) == "$*" ]]; }
  contents() { tail -n "+$since" "$log" | grep -F "shelf result $1 "; }
  shown_settled() { wait_for "expected a Shelf panel" shown; settle_shell; actual_layer >/dev/null; }
  capture() {
    local phase=$1 i
    mkdir -p "$OUT/$phase"
    # Save actual compositor presentations on a real clock, not designer keyframes. Timestamps are relative
    # to the timestamp just before the virtual input; compression/file IO can skip frames.
    for i in $(seq -w 1 24); do
      printf "%s %s\n" "$i" "$(ms)" >> "$OUT/$phase/frames.tsv"
      timeout 5s grim -l 1 "$OUT/$phase/$i.png"
      "$ANDROMEDA" layers --json > "$OUT/$phase/frame-$i.layers.json"
      sleep .015
    done
  }
  track() {
    local phase=$1 capture_pid
    shift
    capture "$phase" &
    capture_pid=$!
    wait_for "initial presented frame missing for $phase" test -s "$OUT/$phase/01.png"
    ms > "$OUT/$phase/trigger-ms.txt"
    "$@"
    wait "$capture_pid"
  }
  card_stamp() { awk "\$1 == \"shelf\" && \$2 == \"card-frame\" {print \$3,\$4,\$5,\$6,\$7}" "$log" | tail -1; }
  layer_churn() { grep -Ec "new layer surface ns=andromeda-panel " "$OUT/andromeda.log" || true; }
  verify_morph() {
    local phase=$1 host0 x0 y0 w0 h0 host1 x1 y1 w1 h1 restore
    restore=$(layer_churn)
    [[ "$restore" == "$mode_layers" ]]
    read -r host0 x0 y0 w0 h0 <<< "$2"
    read -r host1 x1 y1 w1 h1 <<< "$(card_stamp)"
    [[ -n $host0 && "$host0" == "$host1" ]]
    # The default top-mounted shelf keeps the same horizontal centre and top edge.
    (( 2*x0 + w0 >= 2*x1 + w1 - 2 && 2*x0 + w0 <= 2*x1 + w1 + 2 && y0 == y1 ))
    case "$phase" in
      expand) (( w1 > w0 && h1 >= h0 ));;
      collapse) (( w1 < w0 && h1 <= h0 ));;
    esac
    tail -n "+$mode_since" "$log" | awk -v first="$w0" -v last="$w1" -v host="$host0" -v reduced="$SHELF_TEST_REDUCE" "
       \$1 == \"shelf\" && \$2 == \"card-frame\" {
         if (\$3 != host) stale=1
         if (\$6 > (first<last?first:last) && \$6 < (first>last?first:last)) sizes[\$6]=1
       }
       END { intermediate=0; for (i in sizes) intermediate++; if (reduced==1) exit(stale || intermediate!=0);
             exit(stale || intermediate<2) }
    "
    printf "%s host=%s width=%d→%d centre×2=%d top=%d reduced=%s\n"       "$phase" "$host1" "$w0" "$w1" "$((2*x0+w0))" "$y0" "$SHELF_TEST_REDUCE" | tee -a "$OUT/morph-proof.txt"
  }

  GDK_BACKEND=wayland python3 -I "$TARGET" shelf-motion-source "$H/incoming.txt" > "$OUT/source.log" 2>&1 &
  wait_for "GTK background app did not map" item
  # One directly owned job PID: the fixture cleanup can terminate it even if an input provider stops first.
  mkfifo "$RUNTIME/shelf-keyboard"
  exec 9<>"$RUNTIME/shelf-keyboard"
  "$POINTER" 1280 720 keyboard-only mod none hold <&9 > /dev/null &
  before_focus=$(foreground)
  "$NOCTALIA" msg wallpaper-set "$BACKDROP" >/dev/null
  settle_shell
  stable_grim "$OUT/00-background.png"
  track open ptr mod logo tap 52 mod none
  shown_settled
  click_control downloads
  wait_for "compact Downloads not ready" state_is compact 1
  stable_grim "$OUT/01-compact.png"
  actual_layer > "$OUT/01-compact-layer.json"
  mode_layers=$(layer_churn)
  mode_since=$(($(wc -l < "$log") + 1))
  compact_card=$(card_stamp)
  track expand click_control expand
  wait_for "expanded Downloads not ready" state_is expanded 2
  shown_settled
  stable_grim "$OUT/02-expanded.png"
  actual_layer > "$OUT/02-expanded-layer.json"
  if [[ $SHELF_TEST_REQUIRE_MORPH == 1 ]]; then verify_morph expand "$compact_card"; fi
  no_files
  mode_layers=$(layer_churn)
  mode_since=$(($(wc -l < "$log") + 1))
  expanded_card=$(card_stamp)
  track collapse ptr tap 1
  wait_for "Escape did not collapse to current compact Downloads" state_is compact 1
  shown_settled
  stable_grim "$OUT/03-collapsed.png"
  actual_layer > "$OUT/03-collapsed-layer.json"
  if [[ $SHELF_TEST_REQUIRE_MORPH == 1 ]]; then verify_morph collapse "$expanded_card"; fi
  [[ "$(jq -c .held "$STATE")" == "$(jq -cn --arg p "file://$H/held.txt" --argjson t "$(jq .held[0][1] "$STATE")" "[[\$p,\$t]]")" ]]
  track dismiss ptr tap 1
  wait_for "second Escape did not dismiss Shelf" closed
  wait_for "dismiss did not restore foreground GTK focus" foreground
  [[ $(foreground) == "$before_focus" ]]
  no_files

  # Incoming GTK drag cancellation: hold on the actual visible slot during a captured frame, then leave without
  # dropping. Transfer payload is from the private test GTK session and the held entry must not change.
  w=$(item)
  x=$(( $(jq .x <<< "$w") + $(jq .w <<< "$w") / 4 ))
  y=$(( $(jq .y <<< "$w") + $(jq .h <<< "$w") / 2 ))
  held_before=$(jq -c .held "$STATE")
  mkfifo "$RUNTIME/drag"
  exec 3<>"$RUNTIME/drag"
  "$POINTER" 1280 720 move "$x" "$y" pause 200 press 272 move "$((x+20))" "$y" pause 250 move 920 360 pause 400 \
      move 1198 360 pause 200 move 1200 360 mark edge-held hold move 920 360 pause 250 release 272 <&3 > "$OUT/drag-pointer.log" &
  drag_pid=$!
  wait_for "incoming drag was not held on the shelf edge" grep -Fxq edge-held "$OUT/drag-pointer.log"
  target_slot() {
    "$ANDROMEDA" layers --json | jq -e "any(.[]; .namespace==\"andromeda-shelf\" and .mapped and .w==128)" >/dev/null
  }
  wait_for "no real drop slot while GTK drag is held" target_slot
  grim -l 1 "$OUT/04-incoming-armed.png"
  printf "\n" >&3
  wait "$drag_pid"
  exec 3>&-
  no_slot() {
    "$ANDROMEDA" layers --json | jq -e "all(.[]; .namespace!=\"andromeda-shelf\" or .w!=128 or (.mapped|not))" >/dev/null
  }
  wait_for "cancelled drag left an active drop slot" no_slot
  [[ $(jq -c .held "$STATE") == "$held_before" && $(foreground) == "$before_focus" ]]
  test -f "$H/incoming.txt"
  grim -l 1 "$OUT/05-incoming-cancelled.png"
  no_files
'
echo "PASS Shelf motion capture, compact/expanded endpoints, no Files toplevel, Escape focus restore, and cancelled incoming GTK drag"
