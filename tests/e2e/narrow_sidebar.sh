#!/usr/bin/env bash
# The sidebar of a window too narrow for one beside its content: a strip of icons, from which the whole sidebar opens over
# the content. Text Editor and Viewer (a strip of sections), Files and Terminal (a strip of places) in a tile, on an output as wide
# as the tile should be.
# Fails when:
#   - an app does not get as narrow as its tile, or the sidebar lies over the content before anyone asked for it,
#   - it opens for a pointer that only passes the strip, or does not open for one that rests there,
#   - the section that opens is not the one whose symbol the pointer rests on, or does not follow it to another symbol,
#   - the content moves while the sidebar is open, or an icon of Files does,
#   - it does not fold back when the pointer leaves, or opens over the button in Terminal's strip,
#   - F9 does not bring it with every word of its search field, switch and document list readable,
#   - a chosen document, Escape or a press beside it leaves it lying over the content,
#   - Ctrl+F in the Viewer does not bring the search field, or a file dragged onto Files' strip does not open it,
#   - the sidebar is not back beside the content when the window is wide again.
# Writes <app>.log and the pictures <app>-1-narrow.png, -2-hover.png, -3-open.png and -4-wide.png to $OUT (default
# ./artifacts/narrow-sidebar).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/narrow-sidebar}
source "$(dirname "$0")/lib.sh"
command -v tesseract > /dev/null || { echo "SKIP: missing tesseract"; exit 77; }
mkdir -p "$OUT"
boot_headless 1
cp "$RUNTIME/andromeda.toml" "$RUNTIME/base.toml"
# output WIDTH: the output, and the tile that fills it.
output() {
  { cat "$RUNTIME/base.toml"; printf '\n[layout]\nmode = "dwindle"\n\n[output.HEADLESS-1]\nmode = "%sx720@60"\nscale = 1.0\n' "$1"; } > "$RUNTIME/andromeda.toml"
  run "$ANDROMEDA" msg config-reload > /dev/null
  SCREEN=$1
}
fail() { echo "FAIL: $*"; exit 1; }
HOME_DIR=$RUNTIME/home
DOCS=$HOME_DIR/Documents
mkdir -p "$DOCS/Seeds" "$HOME_DIR/.config"
printf '# Garden\n\nTomatoes along the south wall.\n\n## Paths\n\nGravel from the gate to the shed.\n' > "$DOCS/garden.md"
printf 'Bread\nApples\n' > "$DOCS/shopping.txt"
python3 -I - "$DOCS" <<'PY'
import sys
import cairo
for name in ("Garden", "Shopping"):
    surface = cairo.PDFSurface(f"{sys.argv[1]}/{name}.pdf", 595, 842)
    c = cairo.Context(surface)
    c.set_font_size(18)
    for i in range(3):
        c.move_to(72, 90)
        c.show_text(f"{name}, page {i + 1}")
        c.show_page()
    surface.finish()
PY

bus_info=$(dbus-daemon --config-file="$ROOT/tests/e2e/private-bus.conf" --fork --print-address=1 --print-pid=1)
BUS=$(sed -n 1p <<< "$bus_info")
BUS_PID=$(sed -n 2p <<< "$bus_info")
trap 'kill "$BUS_PID" 2> /dev/null || true; kill $(jobs -p) 2> /dev/null || true; wait 2> /dev/null; rm_runtime' EXIT
WAIT_S=10

win() { run "$ANDROMEDA" windows --json | jq -c "[.. | objects | select(.app_id? == \"$APP\")][0] // empty"; }
mapped() { local w; w=$(win); [[ -n $w && $(jq .w <<< "$w") -gt 0 ]]; }
gone() { [[ -z $(win) ]]; }
mark() { wc -l < "$LOG"; }
between() { local w; w=$(win | jq .w); ((w > $1 && w <= $2)); }
# width WIDTH: a tile about that wide.
width() {
  output "$1"
  poll_for "$WAIT_S" between $(($1 - 60)) "$1" || fail "$APP is $(win | jq .w) wide, not about $1"
}
# picture NAME: the window alone.
picture() {
  settle
  run grim -g "$(win | jq -r '"\(.x),\(.y) \(.w)x\(.h)"')" "$OUT/$1.png"
}
# words NAME LEFT TOP: what the 240 px wide sidebar in the picture says, from there.
words() {
  magick "$OUT/$1.png" -crop "248x600+$2+$3" +repage -resize 300% -colorspace Gray -auto-level "$OUT/$1-sidebar.png"
  # Rows of words and lone words: each way of reading misses some of the other.
  { tesseract "$OUT/$1-sidebar.png" - --psm 6; tesseract "$OUT/$1-sidebar.png" - --psm 11; } 2> /dev/null
}
# P COMMAND...: the pointer; `at X Y` in it is a point of the window. It stays where the last command put it.
P() {
  local w x y args=()
  w=$(win); x=$(jq .x <<< "$w"); y=$(jq .y <<< "$w")
  while (($#)); do
    if [[ $1 == at ]]; then args+=(move $((x + $2)) $((y + $3))); shift 3; else args+=("$1"); shift; fi
  done
  run "$ROOT/compositor/build-debug/tests/pointer-client" "$SCREEN" 720 "${args[@]}" > /dev/null
}
start() { # NAME BINARY ARGUMENT...
  LOG=$OUT/$1.log
  output 1200
  spawn env DBUS_SESSION_BUS_ADDRESS="$BUS" HOME="$HOME_DIR" XDG_CONFIG_HOME="$HOME_DIR/.config" \
    XDG_STATE_HOME="$HOME_DIR/.local/state" ANDROMEDA_LOG_LEVEL=debug DESK_FILES_GEOMETRY=1 \
    ANDROMEDA_PREVIEW_HELPER="$PREVIEW_HELPER" "${@:2}" > "$LOG" 2>&1
  PID=$!
  wait_for "no window of $1" mapped
  settle
}
end() {
  kill "$PID"
  wait_for "$1 did not end" gone
}
shown() { grep -c "floating sidebar shown" "$LOG" || true; }
# hold NAME AT...: a picture while the pointer rests there, then it leaves.
hold() {
  local name=$1 from
  shift
  from=$(mark)
  P "$@" pause 2600 at 420 500 pause 500 &
  local pointer=$!
  wait_log "$from" "floating sidebar shown" || fail "$name: the sidebar does not open for a pointer that rests on the strip"
  sleep 0.8
  picture "$name"
  wait "$pointer"
  wait_log "$from" "floating sidebar hidden" || fail "$name: the sidebar does not fold back when the pointer leaves"
}
# still NAME: nothing right of the sidebar moved between the first picture and the one with the sidebar open.
still() {
  local off
  off=$(magick "$OUT/$1-1-narrow.png" "$OUT/$1-2-hover.png" -crop "120x600+376+40" +repage -metric AE -fuzz 6% -compare -format "%[distortion]" info: 2> /dev/null)
  awk -v off="$off" 'BEGIN { exit !(off < 300) }' || fail "$1: the content moved while the sidebar was open ($off pixels)"
}
# narrow NAME: the strip alone, and a pointer that passes it.
narrow() {
  width 520
  P at 420 500 pause 60 # no row under it in either picture
  sleep 0.4
  picture "$1-1-narrow"
  [[ $(shown) == 0 ]] || fail "$1: the sidebar lies over the content unasked"
  P at 28 300 pause 60 at 420 500 pause 500
  [[ $(shown) == 0 ]] || fail "$1: the sidebar opens for a pointer that only passes the strip"
}
# open NAME WORD...: F9 brings it, whole; NAME's words are read from LEFT.
open() {
  local name=$1 at text
  shift
  at=$(mark)
  run wtype -s 200 -k F9
  wait_log "$at" "floating sidebar shown" || fail "$name: F9 does not bring the sidebar in a narrow window"
  sleep 0.6
  picture "$name-3-open"
  text=$(words "$name-3-open" "$LEFT" "$TOP")
  for word in "$@"; do
    grep -qiF "$word" <<< "$text" || fail "$name: the sidebar does not say \"$word\", only: $(tr -s '\n' ' ' <<< "$text")"
  done
}
closes() { # NAME WHAT FROM
  wait_log "$3" "floating sidebar hidden" || fail "$1: $2 leaves the sidebar over the content"
}

PREVIEW_HELPER=${PREVIEW_HELPER:-$ROOT/apps/viewer/build/subprojects/andromeda-preview/andromeda-preview-helper}
LEFT=56
TOP=40

APP=dev.andromeda.TextEditor
start editor "${EDITOR_APP:-$ROOT/apps/editor/build/andromeda-editor}" "$DOCS/garden.md" "$DOCS/shopping.txt"
narrow editor
at=$(mark)
hold editor-2-hover at 28 62 # Folder, the second symbol
wait_log "$at" "sidebar section 1$" || fail "editor: the section under the pointer did not open"
still editor
at=$(mark)
P at 28 62 pause 700 at 28 96 pause 600 at 420 500 pause 500
wait_log "$at" "sidebar section 2$" || fail "editor: the open sidebar does not follow the pointer to the next symbol"
wait_log "$at" "floating sidebar hidden" || fail "editor: the sidebar stays after the pointer"
at=$(mark)
P at 28 28 pause 60 click 272 pause 400 at 420 500 pause 700 # Open: a click keeps it
[[ $(tail -n "+$((at + 1))" "$LOG" | grep -c "floating sidebar hidden") == 0 ]] || fail "editor: a click on a symbol does not keep the sidebar"
P at 420 500 pause 60 click 272
closes editor "a press beside it" "$at"
open editor "Quick open" Folder Outline Search garden.md shopping.txt
at=$(mark)
P at 156 200 pause 60 click 272 at 420 500 pause 500 # garden.md
closes editor "a chosen document" "$at"
at=$(mark)
run wtype -s 200 -k F9
wait_log "$at" "floating sidebar shown" || fail "editor: F9 does not bring the sidebar a second time"
run wtype -s 200 -k Escape
closes editor Escape "$at"
width 1000
picture editor-4-wide
grep -qi "Quick open" <<< "$(words editor-4-wide 0 0)" || fail "editor: no sidebar beside the text at 1000"
end "the Text Editor"
echo "PASS the Text Editor"

APP=dev.andromeda.Viewer
start viewer "${VIEWER:-$ROOT/apps/viewer/build/andromeda-viewer}" "$DOCS/Garden.pdf" "$DOCS/Shopping.pdf"
wait_log 0 "shown pdf page 1" 10 || fail "viewer: page 1 was not rendered"
narrow viewer
at=$(mark)
hold viewer-2-hover at 28 62
wait_log "$at" "sidebar section 1$" || fail "viewer: the section under the pointer did not open"
still viewer
open viewer Documents Garden Shopping Pages Notes
at=$(mark)
P at 156 144 pause 60 click 272 at 420 500 pause 500 # Garden.pdf
closes viewer "a chosen document" "$at"
at=$(mark)
run wtype -s 200 -M ctrl -k f -m ctrl
wait_log "$at" "floating sidebar shown" || fail "viewer: Ctrl+F does not bring the search field"
P at 420 500 pause 500 # typing in it holds it, wherever the pointer goes
[[ $(tail -n "+$((at + 1))" "$LOG" | grep -c "floating sidebar hidden") == 0 ]] || fail "viewer: the pointer takes the search field away"
run wtype -s 200 -k Escape
closes viewer Escape "$at"
width 1000
picture viewer-4-wide
grep -qi "Documents" <<< "$(words viewer-4-wide 0 0)" || fail "viewer: no sidebar beside the page at 1000"
end "the Viewer"
echo "PASS the Viewer"

# Both link libghostty-vt, which not every build has.
FILES=${FILES:-$ROOT/apps/files/build/andromeda-files}
TERMINAL_APP=${TERMINAL_APP:-$ROOT/apps/terminal/build/andromeda-terminal}
if [[ ! -x $FILES ]]; then
  echo "SKIP Files and Terminal: no $FILES"
  exit 0
fi
APP=dev.andromeda.Files
LEFT=0
TOP=0
start files "$FILES" "$DOCS"
wait_log 0 "geometry item Seeds" 10 || fail "files: the folder was not listed"
# place NAME: "x y" of a sidebar icon's row in the log's last layout.
place() { grep -E "geometry place $1 " "$LOG" | tail -n 1 | awk '{print $(NF-1), $NF}'; }
narrow files
read -r _ y0 <<< "$(place Recents)"
hold files-2-hover at 28 300
still files
read -r _ y1 <<< "$(grep -E "geometry place Recents " "$LOG" | awk '$(NF-1) > 60 {print $(NF-1), $NF}' | tail -n 1)"
[[ -n $y1 && $y0 == "$y1" ]] || fail "files: Recents is at height $y0 in the strip and $y1 in the sidebar"
open files Favourites Recents Locations Tags Trash
at=$(mark)
run wtype -s 200 -k Escape
closes files Escape "$at"
sleep 0.8 # the pointer over a sidebar that still goes would bring it back
at=$(mark)
M=$(grep -oE "geometry surface-margin [0-9]+" "$LOG" | tail -n 1 | awk '{print $NF}')
read -r fx fy <<< "$(grep -E "geometry item shopping.txt " "$LOG" | tail -n 1 | awk '{print $(NF-1), $NF}')"
fx=$((fx - M)); fy=$((fy - M))
P at "$fx" "$fy" pause 100 press 272 pause 150 at $((fx - 20)) "$fy" pause 100 at 100 400 pause 100 at 28 400 pause 900 at 420 500 pause 500 release 272 pause 300
wait_log "$at" "floating sidebar shown" || fail "files: a file dragged onto the strip does not open the sidebar"
closes files "a drag that left" "$at"
width 1000
picture files-4-wide
grep -qi "Favourites" <<< "$(words files-4-wide 0 0)" || fail "files: no sidebar beside the files at 1000"
echo "PASS Files"

if [[ ! -x $TERMINAL_APP ]]; then
  echo "SKIP Terminal: no $TERMINAL_APP"
  exit 0
fi
end Files
APP=dev.andromeda.Terminal
start terminal env SHELL=/bin/sh "$TERMINAL_APP"
narrow terminal
P at 28 24 pause 700 at 420 500 pause 300
[[ $(shown) == 0 ]] || fail "terminal: the sidebar opens over the button for a new session"
hold terminal-2-hover at 28 72 # the session
grep -qi "Sessions" <<< "$(words terminal-2-hover 0 0)" || fail "terminal: no search field in the sidebar"
echo "PASS Terminal"
