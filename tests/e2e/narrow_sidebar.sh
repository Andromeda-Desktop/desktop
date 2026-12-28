#!/usr/bin/env bash
# Text Editor and Viewer in a window too narrow for a sidebar beside the content: the sidebar floats over it, whole.
# The window is a tile, on an output as wide as it should be.
# Fails when:
#   - the sidebar does not float in a tile 504 px wide, or lies over the content before anyone asked for it,
#   - F9 does not bring it with every word of its search field, switch and document list readable,
#   - a document chosen in it, or Escape, leaves it lying over the content,
#   - Ctrl+F in the Viewer does not bring the search field,
#   - the sidebar is not back beside the content when the window is wide again.
# Writes <app>.log and the pictures <app>-1-narrow.png, -2-open.png, -3-chosen.png and -4-wide.png to $OUT (default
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
DOCS=$RUNTIME/home/Documents
mkdir -p "$DOCS"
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
# words NAME FROM: what the picture's 240 px wide sidebar, from FROM px down, says.
words() {
  magick "$OUT/$1.png" -crop "248x600+0+$2" +repage -resize 300% -colorspace Gray -auto-level "$OUT/$1-sidebar.png"
  # Rows of words and lone words: each way of reading misses some of the other.
  { tesseract "$OUT/$1-sidebar.png" - --psm 6; tesseract "$OUT/$1-sidebar.png" - --psm 11; } 2> /dev/null
}
click() { # X Y in the window
  local w; w=$(win)
  run "$ROOT/compositor/build-debug/tests/pointer-client" "$SCREEN" 720 move "$(jq ".x + $1" <<< "$w")" "$(jq ".y + $2" <<< "$w")" \
    pause 60 click 272 > /dev/null
}
start() { # NAME BINARY FILE...
  LOG=$OUT/$1.log
  output 1200
  spawn env DBUS_SESSION_BUS_ADDRESS="$BUS" ANDROMEDA_LOG_LEVEL=debug ANDROMEDA_PREVIEW_HELPER="$PREVIEW_HELPER" "${@:2}" > "$LOG" 2>&1
  PID=$!
  wait_for "no window of $1" mapped
  settle
}
check() { # NAME WORD...
  local name=$1 at text
  shift
  width 520
  picture "$name-1-narrow"
  ! grep -q "floating sidebar shown" "$LOG" || fail "$name: the sidebar lies over the content unasked"
  at=$(mark)
  run wtype -s 200 -k F9
  wait_log "$at" "floating sidebar shown" || fail "$name: F9 does not bring the sidebar in a narrow window"
  picture "$name-2-open"
  text=$(words "$name-2-open" 40)
  for word in "$@"; do
    grep -qiF "$word" <<< "$text" || fail "$name: the sidebar does not say \"$word\", only: $(tr -s '\n' ' ' <<< "$text")"
  done
}

PREVIEW_HELPER=${PREVIEW_HELPER:-$ROOT/apps/viewer/build/subprojects/andromeda-preview/andromeda-preview-helper}

APP=dev.andromeda.TextEditor
start editor "${EDITOR_APP:-$ROOT/apps/editor/build/andromeda-editor}" "$DOCS/garden.md" "$DOCS/shopping.txt"
check editor "Quick open" Folder Outline Search garden.md shopping.txt
at=$(mark)
click 100 200 # garden.md
wait_log "$at" "floating sidebar hidden" || fail "editor: the sidebar stays over the document that was chosen in it"
picture editor-3-chosen
at=$(mark)
run wtype -s 200 -k F9
wait_log "$at" "floating sidebar shown" || fail "editor: F9 does not bring the sidebar a second time"
run wtype -s 200 -k Escape
wait_log "$at" "floating sidebar hidden" || fail "editor: Escape leaves the sidebar over the text"
width 1000
picture editor-4-wide
grep -qi "Quick open" <<< "$(words editor-4-wide 0)" || fail "editor: no sidebar beside the text at 1000"
kill "$PID"
wait_for "the Text Editor did not end" gone
echo "PASS the Text Editor's sidebar is whole in a narrow window"

APP=dev.andromeda.Viewer
start viewer "${VIEWER:-$ROOT/apps/viewer/build/andromeda-viewer}" "$DOCS/Garden.pdf" "$DOCS/Shopping.pdf"
wait_log 0 "shown pdf page 1" 10 || fail "viewer: page 1 was not rendered"
check viewer Documents Garden Shopping Pages Notes
at=$(mark)
click 100 130 # Garden.pdf
wait_log "$at" "floating sidebar hidden" || fail "viewer: the sidebar stays over the document that was chosen in it"
picture viewer-3-chosen
at=$(mark)
run wtype -s 200 -M ctrl -k f -m ctrl
wait_log "$at" "floating sidebar shown" || fail "viewer: Ctrl+F does not bring the search field"
run wtype -s 200 -k Escape
wait_log "$at" "floating sidebar hidden" || fail "viewer: Escape leaves the sidebar over the page"
width 1000
picture viewer-4-wide
grep -qi "Documents" <<< "$(words viewer-4-wide 0)" || fail "viewer: no sidebar beside the page at 1000"
echo "PASS the Viewer's sidebar is whole in a narrow window"
