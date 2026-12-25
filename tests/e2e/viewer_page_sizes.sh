#!/usr/bin/env bash
# Viewer: a PDF whose pages differ in size: an upright page, a wide one with a link on a blue block, and a narrow red one.
# Fails when:
#   - the wide page is not shown in its own shape (its blue block is squeezed or cut),
#   - a click on the block does not follow the link to page 3.
# Writes viewer-first.log and the pictures 1-wide.png and 2-narrow.png to $OUT (default ./artifacts/viewer-page-sizes).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/viewer-page-sizes}
source "$(dirname "$0")/lib.sh"
VIEWER=${VIEWER:-$ROOT/apps/viewer/build/andromeda-viewer}
PREVIEW_HELPER=${PREVIEW_HELPER:-$ROOT/apps/viewer/build/subprojects/andromeda-preview/andromeda-preview-helper}
APP=dev.andromeda.Viewer
boot_headless 1

fail() { echo "FAIL: $*"; exit 1; }
FILE=$RUNTIME/home/docs/Mixed.pdf
mkdir -p "$(dirname "$FILE")"
python3 -I - "$FILE" <<'PY'
import cairo, sys
s = cairo.PDFSurface(sys.argv[1], 595, 842)
c = cairo.Context(s)
def words(x, y, text):
    c.set_source_rgb(0, 0, 0); c.set_font_size(20); c.move_to(x, y); c.show_text(text)
words(72, 100, "The first page"); c.show_page()
s.set_size(1000, 500); words(72, 100, "The wide page")
c.tag_begin(cairo.TAG_LINK, "page=3 pos=[0 0] rect=[800 300 120 80]"); c.tag_end(cairo.TAG_LINK)
c.set_source_rgb(0, 0, 1); c.rectangle(800, 300, 120, 80); c.fill(); c.show_page()
# As tall as the wide one: cairo places a link by the height of the file's last page.
s.set_size(300, 500); c.set_source_rgb(1, 0, 0); c.rectangle(0, 0, 300, 500); c.fill()
words(40, 100, "The narrow page"); c.show_page()
words(40, 100, "The last page"); c.show_page()
s.finish()
PY
# The boxes of the blue and of the red in a picture, each as "left top right bottom" ("" without any).
cat > "$RUNTIME/boxes.py" <<'PY'
import cairo, sys
image = cairo.ImageSurface.create_from_png(sys.argv[1])
data, stride = image.get_data(), image.get_stride()
def box(test):
    found = [(x, y) for y in range(0, image.get_height(), 2) for x in range(260, image.get_width(), 2)
             if test(*data[y * stride + x * 4:][:3])]
    return " ".join(str(f(p[axis] for p in found)) for f, axis in ((min, 0), (min, 1), (max, 0), (max, 1))) if found else ""
print(box(lambda b, g, r: b > 220 and g < 40 and r < 40))
print(box(lambda b, g, r: b < 40 and g < 40 and r > 220))
PY

bus_info=$(dbus-daemon --config-file="$ROOT/tests/e2e/private-bus.conf" --fork --print-address=1 --print-pid=1)
BUS=$(sed -n 1p <<< "$bus_info")
BUS_PID=$(sed -n 2p <<< "$bus_info")
trap 'kill "$BUS_PID" 2> /dev/null || true; kill $(jobs -p) 2> /dev/null || true; wait 2> /dev/null; rm_runtime' EXIT
WAIT_S=5
win() { run "$ANDROMEDA" windows --json | jq -c "[.. | objects | select(.app_id? == \"$APP\")][0] // empty"; }
mapped() { local w; w=$(win); [[ -n $w && $(jq .w <<< "$w") -gt 0 ]]; }
unmapped() { [[ -z $(win) ]]; }
logged() { grep -q "$2" "$OUT/viewer-$1.log"; }
start() { # name
  run env DBUS_SESSION_BUS_ADDRESS="$BUS" ANDROMEDA_PREVIEW_HELPER="$PREVIEW_HELPER" ANDROMEDA_LOG_LEVEL=debug \
    "$VIEWER" "$FILE" > "$OUT/viewer-$1.log" 2>&1 &
  wait_for "no Viewer window ($1)" mapped
  wait_for "page 1 was not rendered ($1)" logged "$1" "shown pdf page 1"
}
action() {
  DBUS_SESSION_BUS_ADDRESS=$BUS gdbus call --session -d "$APP" -o /dev/andromeda/Viewer \
    -m org.freedesktop.Application.ActivateAction "$1" "[]" '{}' > /dev/null
}
pointer() { run "$ROOT/compositor/build-debug/tests/pointer-client" 1280 720 "$@" > /dev/null; }
# The picture's blue and red box, as arrays.
look() {
  run grim "$OUT/$1.png"
  blue=(); red=()
  { read -ra blue; read -ra red; } < <(python3 -I "$RUNTIME/boxes.py" "$OUT/$1.png")
}
# The blue block of 120 x 80 points is whole and has its shape.
block() {
  look "$1"
  ((${#blue[@]} == 4)) && { local w=$((blue[2] - blue[0])) h=$((blue[3] - blue[1])); ((w > 40 && w * 80 > h * 112 && w * 80 < h * 128)); }
}
narrow() { look "$1"; ((${#red[@]} == 4 && ${#blue[@]} == 0)); }

start first
wait_for "the sizes of the pages did not arrive" logged first "the pages differ in size"
run env DBUS_SESSION_BUS_ADDRESS="$BUS" gdbus call --session -d "$APP" -o /dev/andromeda/Viewer \
  -m org.freedesktop.Application.ActivateAction search "[<'wide'>]" '{}' > /dev/null
wait_for "the search did not reach page 2" logged first "shown hit page 2"
wait_for "the wide page is not shown in its own shape" block 1-wide
pointer move $(((blue[0] + blue[2]) / 2)) $(((blue[1] + blue[3]) / 2)) pause 200 press 272 pause 60 release 272
wait_for "a click on the link of the wide page did not lead to page 3" narrow 2-narrow
echo "PASS pages of other sizes keep their shape, and their links stand where they show"
