#!/usr/bin/env bash
# The compact Shelf's glass boards: new downloads and screenshots stand on Recent too, a board names the file under the
# pointer or the arrow keys, a cover's button keeps its file, a drop stands first, and a long board scrolls sideways.
# shell.shelf.design switches to the classic list and back, and the held files stay.
set -euo pipefail
OUT=$(realpath -m "${OUT:-$PWD/artifacts/shelf-boards}")
source "$(dirname "$0")/lib.sh"
POINTER=$ROOT/compositor/build-debug/tests/pointer-client
TARGET=$ROOT/tests/e2e/dnd_app.py
boot_headless 1
H=$RUNTIME/home
STATE=$H/.local/state/andromeda/shell/shelf.json
mkdir -p "$H/Downloads" "$H/Pictures/Screenshots" "$H/Docs" "$(dirname "$STATE")"
printf 'XDG_DOWNLOAD_DIR="$HOME/Downloads"\nXDG_PICTURES_DIR="$HOME/Pictures"\n' > "$H/.config/user-dirs.dirs"
printf '\n[shell.screenshot]\ndirectory = "%s"\n' "$H/Pictures/Screenshots" >> "$H/.config/andromeda/shell/config.toml"
for n in 1 2 3 4 5 6 7 8; do
  printf 'download %s\n' "$n" > "$H/Downloads/file-$n.txt"
  touch -d "$n hours ago" "$H/Downloads/file-$n.txt"
done
magick -size 320x200 gradient:navy-orange "$H/Pictures/Screenshots/shot.png"
printf 'held\n' > "$H/Docs/held.txt"
printf 'dropped\n' > "$H/Docs/dropped.txt"
jq -n --arg held "file://$H/Docs/held.txt" --argjson parked "$(date +%s)" \
   '{version:1, output:"HEADLESS-1", right:true, position:0.5, held:[[$held,$parked]], owned:[]}' > "$STATE"
export H STATE POINTER TARGET DESK_SHELF_GEOMETRY=1

with_noctalia '
  WAIT_S=8
  log=$OUT/noctalia.log
  ptr() { "$POINTER" 1280 720 "$@" > /dev/null; }
  fail() { echo "FAIL: $1"; "$NOCTALIA" msg panel-state || true; cat "$STATE"; grep "^shelf" "$log" | tail -40; }
  fresh() { tail -n "+$since" "$log"; }
  reset_log() { since=$(($(wc -l < "$log") + 1)); }
  shown() { [[ $("$NOCTALIA" msg panel-state) == shelf* ]]; }
  board() { [[ $(awk -v b="$1" "\$1 == \"shelf\" && \$2 == \"board\" && \$3 == b {print \$4}" "$log" | tail -1) == "$2" ]]; }
  # A result on the board whose grid starts at that height: the same file can stand on two boards.
  on_board() {
    awk -v b="$1" -v f="$2" "
      \$1 == \"shelf\" && \$2 == \"origin\" {ry=\$4; ty=\$6; delete at}
      \$1 == \"shelf\" && \$2 == \"board\" {top[\$3]=\$5 - ty + ry; high[\$3]=\$6}
      \$1 == \"shelf\" && \$2 == \"result\" && \$3 == f && \$5 >= top[b] && \$5 <= top[b] + high[b] {found=\$4 \" \" \$5}
      END {print found}" "$log"
  }
  point() { local x y; read -r x y <<< "$(on_board "$1" "$2")"; shelf_mapped_point "$log" "$x" "$y"; }
  held() { jq -e --arg p "file://$1" ".held[0][0] == \$p and (.held | length) == $2" "$STATE" > /dev/null 2>&1; }
  named() { fresh | grep -Fxq "shelf named $1 $2"; }

  mkfifo "$RUNTIME/shelf-keyboard"
  exec 9<>"$RUNTIME/shelf-keyboard"
  "$POINTER" 1280 720 keyboard-only mod none hold <&9 > /dev/null &
  GDK_BACKEND=wayland python3 -I "$TARGET" shelf-boards-source "$H/Docs/dropped.txt" > "$OUT/source.log" 2>&1 &
  source_window() { "$ANDROMEDA" windows --json | jq -ce "[.. | objects | select(.title? == \"shelf-boards-source\")][0] // empty"; }
  wait_for "the drag source did not map" source_window
  settle_shell

  reset_log
  ptr mod logo tap 52 mod none
  wait_for "Super+. did not open Shelf" shown
  # Eight downloads and one screenshot.
  wait_for "Recent lacks the new downloads or the screenshot" board recent 9
  wait_for "Downloads is not on its board" board downloads 8
  wait_for "Screenshots is not on its board" board screenshots 1
  settle_shell
  grim "$OUT/open.png"

  # The arrow keys: from the held board down to Recent, on along it, and down to Downloads.
  reset_log
  ptr tap 108
  wait_for "Down did not reach Recent" named 0 shot.png
  ptr tap 106
  wait_for "Right did not move along Recent" named 0 file-1.txt
  settle_shell
  grim "$OUT/keyboard.png"
  ptr tap 103
  wait_for "Up did not reach the held board" named -1 held.txt

  # The pointer: the board says the name, and the inner round button keeps the file.
  reset_log
  read -r x y <<< "$(point downloads file-2.txt)"
  ptr move "$x" "$y"
  wait_for "the board did not name the file under the pointer" named 1 file-2.txt
  settle_shell
  grim "$OUT/hover.png"
  ptr move "$((x - 6))" "$((y - 30))" pause 60 click 272
  wait_for "the button did not keep the file" held "$H/Downloads/file-2.txt" 2
  shown

  # A drag over the panel makes a place at the front, and the drop stands there. The press beside the panel closes it,
  # so the shortcut brings it back while the file is in the hand.
  w=$(source_window)
  sx=$(( $(jq .x <<< "$w") + 16 )) # beside the panel
  sy=$(( $(jq .y <<< "$w") + $(jq .h <<< "$w") / 2 ))
  read -r x y <<< "$(point recent file-1.txt)"
  mkfifo "$RUNTIME/drag"
  exec 3<>"$RUNTIME/drag"
  "$POINTER" 1280 720 move "$sx" "$sy" pause 200 press 272 move "$((sx + 20))" "$sy" pause 250 mark lifted hold \
      move "$x" "$y" pause 200 move "$((x + 1))" "$y" mark over hold release 272 <&3 > "$OUT/drag.log" &
  drag=$!
  wait_for "the drag did not start" grep -Fxq lifted "$OUT/drag.log"
  shown || ptr mod logo tap 52 mod none
  wait_for "Shelf did not open during a drag" shown
  settle_shell
  printf "\n" >&3
  wait_for "the drag did not reach the panel" grep -Fxq over "$OUT/drag.log"
  settle_shell
  grim "$OUT/drag.png"
  printf "\n" >&3
  wait "$drag"
  wait_for "the dropped file does not stand first" held "$H/Docs/dropped.txt" 3
  shown
  settle_shell
  grim "$OUT/dropped.png"

  # A long board scrolls sideways under the wheel.
  read -r x y <<< "$(point downloads file-2.txt)"
  reset_log
  ptr move "$x" "$y" notch 1 notch 1 notch 1 pause 500 relative 1 0
  moved_on() { fresh | grep -Eq "^shelf named 1 file-[4-8].txt$"; }
  wait_for "the wheel did not scroll the board" moved_on
  settle_shell
  grim "$OUT/scrolled.png"
  closed() { [[ $("$NOCTALIA" msg panel-state) == none ]]; }
  ptr mod logo tap 52 mod none
  wait_for "Super+. did not close Shelf" closed

  # The other look holds the same files, and the way back does too. The classic list shows one place, the boards three.
  lists() { [[ $(fresh | awk "\$1 == \"shelf\" && \$2 == \"tray-layout\" {n = 0} \$1 == \"shelf\" && \$2 == \"results\" {++n} END {print n + 0}") == "$1" ]]; }
  holds() { fresh | grep -q "^shelf geometry $1 "; }
  for look in classic glass; do
    "$NOCTALIA" msg config-set shell.shelf.design "\"$look\"" > /dev/null
    reset_log
    ptr mod logo tap 52 mod none
    wait_for "the $look look did not open" shown
    wait_for "the $look look lost the held files" holds 3
    if [[ $look == classic ]]; then wait_for "the classic look is not one list" lists 1; else wait_for "the boards did not come back" lists 3; fi
    held "$H/Docs/dropped.txt" 3
    settle_shell
    grim "$OUT/look-$look.png"
    ptr tap 1
    wait_for "Escape did not close the $look look" closed
  done
'
echo "PASS compact Shelf boards"
