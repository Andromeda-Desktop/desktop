#!/usr/bin/env bash
set -euo pipefail
source "$(dirname "$0")/lib.sh"
fail() { echo "FAIL $*"; exit 1; }
APP=dev.andromeda.Files
HOME_DIR="$RUNTIME/home"
SRC="$HOME_DIR/Desktop"
LOG="$OUT/files.log"
boot_headless 1
if [[ "$SCALE" = 1.5 ]]; then
  printf '\n[output.HEADLESS-1]\nmode = "1920x1080@60"\nscale = 1.5\n' >> "$RUNTIME/andromeda.toml"
  run "$ANDROMEDA" msg config-reload > /dev/null
fi
sc() { run "$ANDROMEDA" outputs --json | jq -e --arg s "$SCALE" '.[0].scale == ($s|tonumber)' > /dev/null; }
poll_for 5 sc || { run "$ANDROMEDA" outputs --json; fail "display scale $SCALE"; }
run "$ANDROMEDA" outputs --json > "$OUT/outputs.json"
mkdir -p "$SRC"/{Documents,Projects,Music,Video} "$HOME_DIR/.local/state/andromeda/dev.andromeda.Files"
printf '%s\n' '{"files":{"show_details":false}}' > "$HOME_DIR/.local/state/andromeda/dev.andromeda.Files/state.json"
touch "$SRC/Artwork.txt"
spawn env DBUS_SESSION_BUS_ADDRESS="$BUS_ADDRESS" HOME="$HOME_DIR" XDG_STATE_HOME="$HOME_DIR/.local/state" \
  XDG_CONFIG_HOME="$HOME_DIR/.config" XDG_CACHE_HOME="$HOME_DIR/.cache" LC_ALL=C.UTF-8 ANDROMEDA_LOG_LEVEL=debug \
  DESK_FILES_GEOMETRY=1 "$FILES" "$SRC" > "$LOG" 2>&1
win() { run "$ANDROMEDA" windows --json | jq -c "[.. | objects | select(.app_id? == \"$APP\")][0] // empty"; }
wait_log 0 "first frame at" 10 || fail "no first frame"
wait_log 0 "listed [0-9]+ in" 10 || fail "no folder listing"
run "$ANDROMEDA" msg window-float-toggle > /dev/null 2>&1 || true
run "$ANDROMEDA" settle > /dev/null
width() {
  # window-modify-width-right takes a fraction whose basis depends on the window mode (usable area, column): measure
  # the px each fraction step gives and correct, so the loop converges on any basis.
  local want=$1 w now before px_per=1920 frac
  for _ in 1 2 3 4 5 6; do
    now=$(win | jq .w)
    (( now >= want - 8 && now <= want + 8 )) && break
    frac=$(awk -v d=$((want - now)) -v p=$px_per 'BEGIN {f = d / p; if (f > 0.9) f = 0.9; if (f < -0.9) f = -0.9; printf "%+.4f", f}')
    before=$now
    run "$ANDROMEDA" msg "window-modify-width-right:$frac" > /dev/null
    # The client commits the new size later: wait for it, or the next step resizes from a stale width.
    width_changed() { now=$(win | jq .w); [[ $now -ne $before ]]; }
    poll_for 2 width_changed || true
    run "$ANDROMEDA" settle > /dev/null
    now=$(win | jq .w)
    (( now != before )) && px_per=$(awk -v d=$((now - before)) -v f="$frac" 'BEGIN {printf "%d", d / f}')
  done
  now=$(win | jq .w)
  (( now >= want - 8 && now <= want + 8 )) || fail "the window is $now wide, not $want"
}


capture() {
  sleep .4
  shot "$1"
  grep "probe-search " "$LOG" | tail -1 | sed 's/.*probe-search //' > "$OUT/$1.geometry"
  win > "$OUT/$1.window"
  echo "$OUT/$1: $(cat "$OUT/$1.geometry") $(cat "$OUT/$1.window")"
}
for w in 1180 1024 860 760 680 600; do
  width "$w"
  capture "width-$w"
done
run wtype -M ctrl -k f -m ctrl
run wtype -s 35 Art
sleep 1
capture search-open
grep -E 'search mode on' "$LOG" >/dev/null || fail "Ctrl+F did not open search"
