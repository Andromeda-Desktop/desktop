#!/usr/bin/env bash
# The islands bar's launcher and workspaces have their own pill (docs/design/rulebook/08-layout.md): the name of the
# focused app, short or long, neither moves nor stretches it. The app's pill beside it ends at 200 px.
# Fails when the first pill changes with the app, or the second runs past its limit. Shots for the eye go to $OUT.
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/left-pill-split}
source "$(dirname "$0")/lib.sh"
UNMAP=$ROOT/compositor/build-debug/tests/unmap-client

boot_headless 1
printf '\n[layout]\nmode = "floating"\n' >> "$RUNTIME/andromeda.toml"
run "$ANDROMEDA" msg config-reload > /dev/null

with_noctalia '
  fail() { echo "FAIL: $*"; exit 1; }
  focused_is() { [[ $("$ANDROMEDA" windows --json | jq -r ".[] | select(.focused == true) | .app_id") == "$1" ]]; }
  # Four equal pictures 1 s apart: a software-drawn frame can take that long, so two close ones prove nothing.
  same=0
  another_picture() {
    grim -t ppm -g "0,0 640x48" "$OUT/now.ppm"
    if cmp -s "$OUT/now.ppm" "$OUT/last.ppm"; then same=$((same + 1)); else same=0; fi
    mv "$OUT/now.ppm" "$OUT/last.ppm"
    [[ $same == 3 ]] || { sleep 1; return 1; }
  }
  bar_rests() {
    same=0
    poll_for 4 another_picture || fail "the bar never came to rest"
  }
  shoot() {
    poll_for 5 focused_is "$1" || fail "$1 is not focused"
    settle_shell
    bar_rests
    cp "$OUT/last.ppm" "$OUT/$2.ppm"
    stable_grim -g "0,0 640x48" "$OUT/$2.png"
  }
  APP_ID=ed FILL_COLOR=0xFF3060C0 "'"$UNMAP"'" ed 400 200 > "$OUT/ed.log" 2>&1 &
  shoot ed short
  APP_ID=an-application-with-a-name-that-runs-on-and-on FILL_COLOR=0xFF30A060 "'"$UNMAP"'" long 400 200 > "$OUT/long.log" 2>&1 &
  shoot an-application-with-a-name-that-runs-on-and-on long
  # The same strip in both pictures, from one column to another. The glass is sampled anew when a window opens behind it
  # and can round a colour one step off, everywhere at once; a word or an edge that moved is dozens of steps.
  same() {
    python3 -I -c "
import sys
def read(path):
    d = open(path, \"rb\").read().split(maxsplit=4)
    return int(d[1]), d[4]
(w, a), (_, b) = read(sys.argv[1]), read(sys.argv[2])
left, right = int(sys.argv[3]), int(sys.argv[4])
step = max(abs(a[i] - b[i]) for i in range(len(a)) if left <= i // 3 % w < right and 8 <= i // 3 // w < 40)
print(\"columns\", left, right, \"largest step\", step)
sys.exit(step > 2)" "$OUT/short.ppm" "$OUT/long.ppm" "$1" "$2"
  }
  same 8 68 || fail "a long app name changed the launcher and workspace pill"
  # Past the first pill (at most 140), the gap and 200 px of app pill the bar is bare wallpaper.
  same 372 432 || fail "the app pill runs past its limit"
  echo "PASS"
'
