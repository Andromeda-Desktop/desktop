#!/usr/bin/env bash
# The held-file row must own its space in compact Shelf at both actual layout scales.
set -euo pipefail
OUT=$(realpath -m "${OUT:-$PWD/artifacts/shelf-tray-layout}")
source "$(dirname "$0")/lib.sh"
POINTER=$ROOT/compositor/build-debug/tests/pointer-client
boot_headless 1
H=$RUNTIME/home
STATE=$H/.local/state/andromeda/shell/shelf.json
SHELF_TEST_SCALE=${SHELF_TEST_SCALE:-1.0}
case "$SHELF_TEST_SCALE" in 1.0|1.25) ;; *) echo "unsupported SHELF_TEST_SCALE" >&2; exit 2;; esac
mkdir -p "$H/Downloads"
printf "file in Downloads\n" > "$H/Downloads/probe.txt"
printf "file to park\n" > "$H/held.txt"
printf 'XDG_DOWNLOAD_DIR="$HOME/Downloads"\n' > "$H/.config/user-dirs.dirs"
printf '\n[accessibility]\nui_scale = %s\n' "$SHELF_TEST_SCALE" >> "$H/.config/andromeda/shell/config.toml"
export H STATE POINTER SHELF_TEST_SCALE DESK_SHELF_GEOMETRY=1

with_noctalia '
  WAIT_S=8
  ptr() { "$POINTER" 1280 720 "$@" > /dev/null; }
  log=$OUT/noctalia.log
  fresh() { tail -n "+$since" "$log"; }
  reset_log() { since=$(($(wc -l < "$log") + 1)); }
  shown() { [[ $("$NOCTALIA" msg panel-state) == shelf* ]]; }
  closed() { [[ $("$NOCTALIA" msg panel-state) == none ]]; }
  geometry() { fresh | awk "\$1 == \"shelf\" && \$2 == \"tray-layout\" {print}" | tail -1; }
  results() { fresh | grep -Eq "shelf results compact $1 [0-9]+ [1-9][0-9]*$"; }
  empty_tray() { geometry | grep -q "^shelf tray-layout 0 0 "; }
  separated() {
    geometry | awk -v s="$SHELF_TEST_SCALE" "
      \$3 == 1 && \$4 == 1 && \$5 >= 88*\$9-1 &&
      \$6 + \$5 <= \$7+1 && \$7 < \$8 &&
      \$9 >= s-0.01 && \$9 <= s+0.01 { ok=1 } END { exit !ok }"
  }
  fail() { echo "$1"; geometry; "$NOCTALIA" msg panel-state || true; test ! -f "$STATE" || cat "$STATE"; }
  held() { jq -e --arg p "file://$H/held.txt" "(.held | length) == 1 and .held[0][0] == \$p" "$STATE" >/dev/null 2>&1; }
  cleared() { jq -e ".held | length == 0" "$STATE" >/dev/null 2>&1; }
  clipboard_ready() { wl-paste --list-types 2>/dev/null | grep -Fxq text/uri-list; }
  open_shelf() {
    ptr mod logo tap 52 mod none
    wait_for "Super+. did not open compact Shelf" shown
    settle_shell
  }
  tab() {
    local x y w
    read -r x y <<< "$(awk "\$1 == \"shelf\" && \$2 == \"control\" && \$3 == \"downloads\" {print \$4, \$5}" "$log" | tail -1)"
    w=$(awk "\$1 == \"shelf\" && \$2 == \"tab-width\" {print int(\$3)}" "$log" | tail -1)
    reset_log
    ptr move "$((x+$1*w/3))" "$y" click 272
  }
  tail -f /dev/null | "$POINTER" 1280 720 keyboard-only mod none hold > /dev/null &
  # The clipboard owns only a local file URI. Shelf parks the path without copying its bytes.
  printf "file://%s/held.txt\r\n" "$H" | wl-copy --type text/uri-list --foreground &
  wait_for "did not establish file clipboard" clipboard_ready

  reset_log
  open_shelf
  wait_for "Empty Shelf showed a held tray" empty_tray
  tab 0
  wait_for "Downloads did not open when Shelf was empty" results 1
  reset_log
  ptr mod control tap 47 mod none
  wait_for "Ctrl+V did not park one file while Shelf was open" held
  wait_for "held row overlaps tabs or search" separated
  geometry | tee "$OUT/after-paste.txt"
  grim "$OUT/one-held.png"
  # Recent is the segment underneath the first held tile in the buggy layout.
  tab -1
  wait_for "held tile intercepted the Recent tab" results 0
  wait_for "held row moved across the tabs on tab change" separated
  ptr tap 1
  wait_for "could not dismiss compact Shelf" closed

  reset_log
  open_shelf
  wait_for "held row overlaps tabs or search after warm reopen" separated
  geometry | tee "$OUT/warm-reopen.txt"
  reset_log
  ptr tap 111
  wait_for "Delete did not clear the held file" cleared
  wait_for "Clearing did not hide the held tray" empty_tray
  test -f "$H/held.txt"
'
echo "PASS compact Shelf reserves the held row at scale $SHELF_TEST_SCALE"
