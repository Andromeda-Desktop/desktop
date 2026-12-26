#!/usr/bin/env bash
# The bar is made anew when the screen changes its size. Fails when the shell is gone after the change came while the
# pointer rested on an app in the bar, before or after its tooltip showed. Freed memory is filled, so that a use of the
# old bar never passes by luck.
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/bar-tooltip-resize}
source "$(dirname "$0")/lib.sh"
export POINTER=$ROOT/compositor/build-debug/tests/pointer-client
export UNMAP=$ROOT/compositor/build-debug/tests/unmap-client
export MALLOC_PERTURB_=165
boot_headless 1
printf '\n[layout]\nmode = "floating"\n\n[output.HEADLESS-1]\nmode = "1280x720@60"\n' >> "$RUNTIME/andromeda.toml"
run "$ANDROMEDA" msg config-reload > /dev/null
printf '\n[bar.default]\nposition = "top"\n\n[weather]\nenabled = false\n\n[dock]\nenabled = true\nplace = "panel"\n' \
  >> "$RUNTIME/home/.config/andromeda/shell/config.toml"

with_noctalia '
  APP_ID=win-a "$UNMAP" win-a 300 200 > /dev/null 2>&1 &
  there() { "$NOCTALIA" msg dock-apps | grep -q "^win-a|"; }
  wait_for "the app is not in the bar" there
  settle_shell
  IFS=, read -r x y < <("$NOCTALIA" msg dock-apps | grep "^win-a|" | cut -d"|" -f4)
  mode=1280x720
  for rest in 0.1 0.2 0.3 0.4 0.5 0.6 0.2 0.3; do
    "$POINTER" 1280 720 move 600 400 pause 50 move "$x" "$y" pause 50 > /dev/null
    sleep "$rest" # real time: the tooltip waits half a second
    if [[ $mode == 1280x720 ]]; then mode=1024x768; else mode=1280x720; fi
    sed -i "/^mode = \"[0-9]/s/\"[^\"]*\"/\"$mode@60\"/" "$RUNTIME/andromeda.toml"
    "$ANDROMEDA" msg config-reload > /dev/null
    sleep 1.5
    "$NOCTALIA" msg dock-apps > /dev/null || { echo "FAIL: the shell is gone after a change $rest s after the pointer came"; exit 1; }
  done
'
echo "ok bar_tooltip_resize"
