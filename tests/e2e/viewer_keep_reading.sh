#!/usr/bin/env bash
# Viewer: a window without a document shows the last ones ("Keep reading"), and each opens where it was left.
# Fails when:
#   - a PDF left on page 7 is not remembered with its path, its page and its length,
#   - an empty window does not show the remembered documents, or shows one that is gone,
#   - a click on the newest cover does not open it on page 7,
#   - a document that was opened and closed, and never scrolled, is not remembered.
# The covers come from thumbnails this script puts in the shared cache. Writes viewer-*.log and the pictures
# 1-keep-reading.png and 2-opened.png to $OUT (default ./artifacts/viewer-keep-reading).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/viewer-keep-reading}
source "$(dirname "$0")/lib.sh"
APP=dev.andromeda.Viewer
STATE=$RUNTIME/home/.local/state/andromeda/$APP/state.json
boot_headless 1

fail() { echo "FAIL: $*"; exit 1; }
FILES=$RUNTIME/home/docs
mkdir -p "$FILES" "$RUNTIME/home/.cache/thumbnails/x-large" "$(dirname "$STATE")"
# Seven documents with covers of their own; six were read before, and one more is remembered but gone.
python3 -I - "$FILES" "$RUNTIME/home/.cache/thumbnails/x-large" "$STATE" <<'PY'
import cairo, hashlib, io, json, os, struct, sys, time, urllib.parse, zlib
folder, cache, state = sys.argv[1:]
DOCS = [("Trail guide", 12, (0.96, 0.97, 0.94), (0.13, 0.35, 0.24), 595, 842), ("The slow harbour", 304, (0.12, 0.25, 0.35), (0.96, 0.93, 0.84), 420, 595),
        ("Invoice 1042", 1, (1, 1, 1), (0.15, 0.15, 0.18), 595, 842), ("Quarter in pictures", 24, (0.93, 0.36, 0.27), (1, 1, 1), 960, 540),
        ("Camera manual", 190, (0.15, 0.15, 0.17), (0.9, 0.9, 0.9), 420, 595), ("Dinner menu", 2, (0.96, 0.93, 0.86), (0.55, 0.16, 0.1), 500, 842),
        ("Floor plan", 1, (1, 1, 1), (0.1, 0.28, 0.5), 842, 595)]
def draw(c, title, number, w, h, paper, ink):
    c.set_source_rgb(*paper); c.paint(); c.set_source_rgb(*ink)
    c.set_font_size(w / 11); c.move_to(w * 0.1, h * 0.2); c.show_text(title if number == 1 else str(number))
    for i in range(12):
        c.rectangle(w * 0.1, h * 0.3 + i * h * 0.045, w * (0.8 if i % 4 != 3 else 0.5), h * 0.012)
    c.fill()
def chunk(kind, data):
    return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data) & 0xffffffff)
now, docs = int(time.time()), {}
for order, (title, pages, paper, ink, w, h) in enumerate(DOCS):
    path = os.path.join(folder, title + ".pdf")
    surface = cairo.PDFSurface(path, w, h); c = cairo.Context(surface)
    for number in range(1, pages + 1):
        draw(c, title, number, w, h, paper, ink); c.show_page()
    surface.finish()
    scale = 512 / max(w, h)
    image = cairo.ImageSurface(cairo.FORMAT_ARGB32, round(w * scale), round(h * scale)); c = cairo.Context(image)
    c.scale(scale, scale); draw(c, title, 1, w, h, paper, ink)
    out = io.BytesIO(); image.write_to_png(out); png = out.getvalue()
    uri = "file://" + urllib.parse.quote(path)
    text = b"".join(chunk(b"tEXt", k + b"\0" + v.encode()) for k, v in
                    ((b"Thumb::URI", uri), (b"Thumb::MTime", str(int(os.stat(path).st_mtime)))))
    with open(os.path.join(cache, hashlib.md5(uri.encode()).hexdigest() + ".png"), "wb") as f:
        f.write(png[:33] + text + png[33:])
    if order > 0:
        docs[hashlib.sha1(path.encode()).hexdigest()] = {"path": path, "page": pages * order // 9, "pages": pages, "fit": "width",
                                                         "zoom": 1.0, "spreads": False, "time": now - order * 86000}
docs["gone"] = {"path": os.path.join(folder, "Gone.pdf"), "page": 3, "pages": 9, "fit": "width", "zoom": 1.0, "time": now}
json.dump({"viewer": {"documents": docs}}, open(state, "w"))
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
start() { # name [file]
  run env DBUS_SESSION_BUS_ADDRESS="$BUS" ANDROMEDA_PREVIEW_HELPER="$PREVIEW_HELPER" ANDROMEDA_LOG_LEVEL=debug \
    "$VIEWER" "${@:2}" > "$OUT/viewer-$1.log" 2>&1 &
  wait_for "no Viewer window ($1)" mapped
}
action() {
  DBUS_SESSION_BUS_ADDRESS=$BUS gdbus call --session -d "$APP" -o /dev/andromeda/Viewer \
    -m org.freedesktop.Application.ActivateAction "$1" "${2:-[]}" '{}' > /dev/null
}

start read "$FILES/Trail guide.pdf"
wait_for "page 1 was not rendered" logged read "shown pdf page 1"
# The keyboard is new to the window: its first key waits until the window has it.
run wtype -s 300 $(printf -- '-k Page_Down -s 100 %.0s' 1 2 3 4 5 6)
remembered() { jq -e --arg path "$FILES/Trail guide.pdf" '.viewer.documents[] | select(.path == $path) | .page == 6 and .pages == 12' "$STATE" > /dev/null; }
run "$ANDROMEDA" settle > /dev/null
action window.close
wait_for "the window did not close" unmapped
wait_for "page 7 was not remembered: $(cat "$STATE")" remembered
echo "PASS the page a document was left on"

start empty
wait_for "the empty window did not show the seven documents" logged empty "keep reading: 7 of 7 documents"
sleep 2
run grim "$OUT/1-keep-reading.png"
w=$(win)
opened=$(date +%s)
run "$ROOT/compositor/build-debug/tests/pointer-client" 1280 720 move "$(jq '.x + 90' <<< "$w")" "$(jq '.y + 200' <<< "$w")" \
  pause 300 press 272 pause 60 release 272 > /dev/null
wait_for "a click on the newest cover did not open it" logged empty "opened pdf 12 pages"
# Scrolled to the first page instead, it would be remembered there.
again() { remembered && jq -e --argjson then "$opened" --arg path "$FILES/Trail guide.pdf" \
  '.viewer.documents[] | select(.path == $path) | .time >= $then' "$STATE" > /dev/null; }
wait_for "it did not open on page 7: $(cat "$STATE")" again
sleep 1
run grim "$OUT/2-opened.png"
echo "PASS a cover opens its document where it was left"

action window.close
wait_for "the window did not close again" unmapped
cp "$FILES/Floor plan.pdf" "$FILES/Only looked at.pdf"
start look "$FILES/Only looked at.pdf"
wait_for "the new file was not rendered" logged look "shown pdf page 1"
action window.close
wait_for "the window of the new file did not close" unmapped
looked() { jq -e --arg path "$FILES/Only looked at.pdf" '.viewer.documents[] | select(.path == $path) | .pages == 1' "$STATE" > /dev/null; }
wait_for "a file that was opened is not among the last ones: $(cat "$STATE")" looked
echo "PASS a document that was only looked at"
