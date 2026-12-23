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
  shoot() {
    poll_for 5 focused_is "$1" || fail "$1 is not focused"
    sleep 0.6 # real time: the name fades in while its pill springs
    settle_shell
    stable_grim -g "0,0 640x48" "$OUT/$2.png"
    stable_grim -g "8,8 60x32" "$OUT/$2-first.png"
    # Past the first pill, the gap and 200 px of app pill the bar is bare wallpaper. The first pill is at most 140.
    stable_grim -g "372,8 60x32" "$OUT/$2-after.png"
  }
  APP_ID=ed FILL_COLOR=0xFF3060C0 "'"$UNMAP"'" ed 400 200 > "$OUT/ed.log" 2>&1 &
  shoot ed short
  APP_ID=an-application-with-a-name-that-runs-on-and-on FILL_COLOR=0xFF30A060 "'"$UNMAP"'" long 400 200 > "$OUT/long.log" 2>&1 &
  shoot an-application-with-a-name-that-runs-on-and-on long
  cmp -s "$OUT/short-first.png" "$OUT/long-first.png" || fail "a long app name changed the launcher and workspace pill"
  cmp -s "$OUT/short-after.png" "$OUT/long-after.png" || fail "the app pill runs past its limit"
  echo "PASS"
'
