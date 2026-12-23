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
  bar_rests() {
    local same=0
    for _ in $(seq 40); do
      grim -t ppm -g "0,0 640x48" "$OUT/now.ppm"
      if cmp -s "$OUT/now.ppm" "$OUT/last.ppm"; then same=$((same + 1)); else same=0; fi
      mv "$OUT/now.ppm" "$OUT/last.ppm"
      [[ $same == 3 ]] && return 0
      sleep 1
    done
    fail "the bar never came to rest"
  }
  shoot() {
    poll_for 5 focused_is "$1" || fail "$1 is not focused"
    settle_shell
    bar_rests
    cp "$OUT/last.ppm" "$OUT/$2.ppm"
    stable_grim -g "0,0 640x48" "$OUT/$2.png"
    stable_grim -g "8,8 60x32" "$OUT/$2-first.png"
    # Past the first pill, the gap and 200 px of app pill the bar is bare wallpaper. The first pill is at most 140.
    stable_grim -g "372,8 60x32" "$OUT/$2-after.png"
  }
  APP_ID=ed FILL_COLOR=0xFF3060C0 "'"$UNMAP"'" ed 400 200 > "$OUT/ed.log" 2>&1 &
  shoot ed short
  APP_ID=an-application-with-a-name-that-runs-on-and-on FILL_COLOR=0xFF30A060 "'"$UNMAP"'" long 400 200 > "$OUT/long.log" 2>&1 &
  shoot an-application-with-a-name-that-runs-on-and-on long
  # Where two pictures differ, for the log: the columns and rows, and the largest step.
  differ() {
    python3 -I -c "
import sys
def read(path):
    d = open(path, \"rb\").read().split(maxsplit=4)
    return int(d[1]), d[4]
(w, a), (_, b) = read(sys.argv[1]), read(sys.argv[2])
hits = [(i // 3 % w, i // 3 // w, abs(a[i] - b[i])) for i in range(len(a)) if a[i] != b[i] and i // 3 % w < 90]
print(\"columns\", min(h[0] for h in hits), max(h[0] for h in hits), \"rows\", min(h[1] for h in hits), max(h[1] for h in hits), \"step\", max(h[2] for h in hits)) if hits else print(\"same\")
" "$OUT/short.ppm" "$OUT/long.ppm"
  }
  cmp -s "$OUT/short-first.png" "$OUT/long-first.png" || { differ; fail "a long app name changed the launcher and workspace pill"; }
  cmp -s "$OUT/short-after.png" "$OUT/long-after.png" || fail "the app pill runs past its limit"
  echo "PASS"
'
