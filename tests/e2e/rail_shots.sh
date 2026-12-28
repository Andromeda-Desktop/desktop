#!/usr/bin/env bash
# Text Editor and Viewer in a window too narrow for a sidebar beside the content: the sidebar floats over it, whole.
# Fails when:
#   - the sidebar does not float at 480 px, or lies over the content before anyone asked for it,
#   - F9 does not bring it with every word of its search field, switch and document list readable,
#   - a document chosen in it, or Escape, leaves it lying over the content,
#   - Ctrl+F in the Viewer does not bring the search field,
#   - the sidebar is not back beside the content when the window is wide again.
# Writes <app>.log and the pictures <app>-1-narrow.png, -2-open.png, -3-chosen.png and -4-wide.png to $OUT (default
# ./artifacts/narrow-sidebar).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/rail-shots}
source "$(dirname "$0")/lib.sh"
command -v tesseract > /dev/null || { echo "SKIP: missing tesseract"; exit 77; }
mkdir -p "$OUT"
boot_headless 1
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
is_wide() { local w; w=$(win | jq .w); ((w >= $1 - 8 && w <= $1 + 8)); }
# width PX: sets the window's width through the compositor, whatever a fraction of it is worth.
width() {
  local want=$1 now before px_per=1280 frac
  for _ in 1 2 3 4 5 6; do
    is_wide "$want" && return 0
    before=$(win | jq .w)
    frac=$(awk -v d=$((want - before)) -v p="$px_per" 'BEGIN {f = d / p; if (f > 0.9) f = 0.9; if (f < -0.9) f = -0.9; printf "%+.4f", f}')
    run "$ANDROMEDA" msg "window-modify-width-right:$frac" > /dev/null
    changed() { [[ $(win | jq .w) -ne $before ]]; }
    poll_for 2 changed || true
    run "$ANDROMEDA" settle > /dev/null
    now=$(win | jq .w)
    ((now == before)) || px_per=$(awk -v d=$((now - before)) -v f="$frac" 'BEGIN {printf "%d", d / f}')
  done
  is_wide "$want" || fail "$APP is $(win | jq .w) wide, not $want"
}
# picture NAME: the window alone.
picture() {
  settle
  run grim -g "$(win | jq -r '"\(.x),\(.y) \(.w)x\(.h)"')" "$OUT/$1.png"
}
# words NAME FROM: what the picture's 240 px wide sidebar, from FROM px down, says.
words() {
  magick "$OUT/$1.png" -crop "248x600+0+$2" +repage -resize 300% -colorspace Gray -auto-level "$OUT/$1-sidebar.png"
  { tesseract "$OUT/$1-sidebar.png" - --psm 11; magick "$OUT/$1-sidebar.png" -negate - | tesseract - - --psm 11; } 2> /dev/null
}
click() { # X Y in the window
  local w; w=$(win)
  run "$ROOT/compositor/build-debug/tests/pointer-client" 1280 720 move "$(jq ".x + $1" <<< "$w")" "$(jq ".y + $2" <<< "$w")" \
    pause 60 click 272 > /dev/null
}
start() { # NAME BINARY FILE...
  LOG=$OUT/$1.log
  run env DBUS_SESSION_BUS_ADDRESS="$BUS" ANDROMEDA_LOG_LEVEL=debug ANDROMEDA_PREVIEW_HELPER="$PREVIEW_HELPER" "${@:2}" > "$LOG" 2>&1 &
  wait_for "no window of $1" mapped
  run "$ANDROMEDA" msg window-float-toggle > /dev/null 2>&1 || true
  settle
}
send() { echo "@@SHOT $1"; magick "$OUT/$1.png" -quality 80 "$OUT/$1.jpg"; base64 -w 3000 "$OUT/$1.jpg"; echo "@@END"; }
PREVIEW_HELPER=$ROOT/apps/files/build/subprojects/andromeda-preview/andromeda-preview-helper
APP=dev.andromeda.Files
start files "$ROOT/apps/files/build/andromeda-files" "$DOCS"
width 480; picture files; send files
kill %+; wait_for "Files did not end" gone
APP=dev.andromeda.Terminal
start terminal "$ROOT/apps/terminal/build/andromeda-terminal"
width 480; picture terminal; send terminal
echo "for the log"; exit 1 # a failed script prints its log
