#!/usr/bin/env bash
# The bar at the bottom and the dock above it, both ready to leave when a window covers them (util/chrome_hiding.h).
# Fails when:
#   - a pointer that comes down fast, in steps that jump over the gap between the dock and the bar, does not bring the
#     dock, or loses it on the bar, at the screen's edge or on the way back up; with a bar that stays and one that hides,
#   - a press on the bar leaves the dock there, or the bar's far ends bring it,
#   - a workspace change makes the bar leave, come back and leave again,
#   - the first click on a workspace is lost, also while the bar still slides in,
#   - the bar comes back in the ink of what it was over before and turns only later.
# Logs and shots go to $OUT (default ./artifacts/chrome-hiding).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/chrome-hiding}
source "$(dirname "$0")/lib.sh"
rm -rf "$OUT"
POINTER=$ROOT/compositor/build-debug/tests/pointer-client
UNMAP=$ROOT/compositor/build-debug/tests/unmap-client
boot_headless 1
printf '\n[layout]\nmode = "floating"\n' >> "$RUNTIME/andromeda.toml"
run "$ANDROMEDA" msg config-reload > /dev/null
CONFIG=$RUNTIME/home/.config/andromeda/shell/config.toml
cp "$CONFIG" "$RUNTIME/base.toml"
export POINTER UNMAP
export ANDROMEDA_LOG_LEVEL=debug # the bar says which island moves and which ink it takes

cat > "$RUNTIME/checks.sh" <<'CHECKS'
failed=0
# Every case runs, so one run shows them all.
miss() { echo "FAIL ($BAR): $*"; "$NOCTALIA" msg dock-state | head -n 1; grim "$OUT/$BAR-fail-$((++failed)).png"; }
ptr() { "$POINTER" 1280 720 "$@" > /dev/null; }
windows=()
open() { APP_ID=$1 FILL_COLOR=$2 "$UNMAP" "$1" 1280 720 > /dev/null 2>&1 & windows+=($!); wait_for "$1 did not map" mapped "$1"; }
mapped() { "$ANDROMEDA" windows --json | jq -e --arg t "$1" 'any(.[]; .title == $t)' > /dev/null; }
dock_is() { "$NOCTALIA" msg dock-state | head -n 1 | grep -q " shown=$1 "; }
away() { ptr move 640 200 pause 50; poll_for 5 dock_is false || miss "the dock does not leave under a window"; settle_shell; }
stays() { sleep 0.8; dock_is true; } # real time: a dock that is let go has left by then
mark() { wc -l < "$OUT/noctalia.log"; }
since() { tail -n +"$(($1 + 1))" "$OUT/noctalia.log" | sed 's/\x1b\[[0-9;]*m//g' | grep -E "$2" || true; }
on_workspace() { "$ANDROMEDA" workspaces --json | jq -e --argjson n "$1" '[.. | objects | select(.active? == true and .index? == $n)] | length > 0' > /dev/null; }

open cover 0xFF202020
settle_shell

# 1. Down in steps of 40: over the dock's place, the gap above the bar and onto the bar.
away
ptr move 640 580 move 640 620 move 640 660 move 640 700
poll_for 2 dock_is true || miss "the dock does not come for a pointer that comes down onto the bar"
stays || miss "the dock leaves while the pointer rests on the bar under it"
ptr move 640 660
stays || miss "the dock leaves on the way up from the bar"
grim "$OUT/$BAR-dock.png"

# 2. All the way to the screen's edge.
away
ptr move 640 560 move 640 719
poll_for 2 dock_is true || miss "the dock does not come for a pointer at the screen's edge"
stays || miss "the dock leaves while the pointer rests at the screen's edge"
ptr move 640 700 move 640 680 move 640 660
stays || miss "the dock leaves on the way up from the screen's edge"

# 3. The bar is not the dock's: not at its far end, and not once it is pressed.
away
ptr move 60 580 move 60 700
stays && miss "the far end of the bar brings the dock"
away
ptr move 640 600 move 640 700
poll_for 2 dock_is true || miss "the dock does not come before the press"
ptr click 272 pause 100
sleep 0.8 # real time: the dock slides out
dock_is false || miss "the dock stays over what the bar opens"
"$NOCTALIA" msg panel-close > /dev/null 2>&1 || true
away

if [[ $BAR == covered ]]; then
  # 4. From an empty workspace, where the bar is shown, to a covered one: it may stay for a look and then leaves once.
  "$ANDROMEDA" msg workspace-switch:2 > /dev/null
  wait_for "workspace 2 is not there" on_workspace 2
  sleep 1.5 # real time: the bar comes and rests
  from=$(mark)
  "$ANDROMEDA" msg workspace-switch:1 > /dev/null
  sleep 1.5 # real time: the look after a workspace change ends
  since "$from" "bar island" > "$OUT/peek.txt"
  for lane in 0 2; do
    moves=$(grep -oE "island $lane (comes|leaves)" "$OUT/peek.txt" | awk '{print $3}' | paste -sd, - || true)
    [[ $moves == leaves ]] || miss "island $lane does not leave once after a workspace change: ${moves:-nothing}"
  done

  # 5. The first click on the second workspace's dot, at once and after the bar came to rest.
  "$ANDROMEDA" msg workspace-switch:2 > /dev/null
  open other 0xFF303030
  for pause in 0 60 150 700; do
    "$ANDROMEDA" msg workspace-switch:1 > /dev/null
    away
    sleep 1 # real time: the look after a workspace change ends
    grim "$OUT/click-$pause-before.png"
    ptr move 82 600 move 82 719 pause "$pause" move 82 696 pause 16 click 272
    grim "$OUT/click-$pause.png"
    poll_for 2 on_workspace 2 || miss "the first click on workspace 2, $pause ms after the bar was asked for, is lost"
  done

  # 6. Hidden over white, back over black, on the same workspace: the ink of the first look is right.
  "$ANDROMEDA" msg workspace-switch:1 > /dev/null
  open white 0xFFFFFFFF
  ptr move 60 600 move 60 719 pause 1500
  away
  sleep 1 # real time: the bar is gone
  open black 0xFF000000
  sleep 0.5
  from=$(mark)
  ptr move 60 600 move 60 719 pause 80
  grim "$OUT/ink-080.png"
  ptr pause 120
  grim "$OUT/ink-200.png"
  ptr pause 200
  grim "$OUT/ink-400.png"
  ptr pause 2000
  grim "$OUT/ink-end.png"
  since "$from" "bar (island|ink)" > "$OUT/ink.txt"
  ink_lines() { cut -c 1-80 "$OUT/ink.txt" | paste -sd';'; }
  turns=$(grep -c "bar ink .* glides" "$OUT/ink.txt" || true)
  (( turns == 0 )) || miss "the bar's ink turns on screen $turns times after it came back: $(ink_lines)"
  grep -q "bar ink .* at once" "$OUT/ink.txt" || miss "the bar does not take the ink of the window it came back over: $(ink_lines)"
fi
kill "${windows[@]}" 2> /dev/null || true
(( failed == 0 ))
CHECKS
export CHECKS=$RUNTIME/checks.sh

status=0
for BAR in never covered; do
  export BAR
  cp "$RUNTIME/base.toml" "$CONFIG"
  printf '\n[accessibility]\nui_scale = 1.0\n\n[bar.default]\nposition = "bottom"\nhide = "%s"\n\n[weather]\nenabled = false\n\n[dock]\nenabled = true\nplace = "edge"\nposition = "bottom"\nhide = "covered"\npinned = ["foot", "mpv", "gimp"]\n' "$BAR" >> "$CONFIG"
  if (with_noctalia 'source "$CHECKS"'); then echo "PASS a bar that hides: $BAR"; else status=1; fi
  cp "$OUT/noctalia.log" "$OUT/noctalia-$BAR.log"
done
exit "$status"
