#!/usr/bin/env bash
# Viewer audit pass 2: outline tab, two documents, image zoom and hover, loading a large PDF.
set -euo pipefail
WT=$(cd "$(dirname "$0")/../../../.." && pwd -P)
OUT=${OUT:-$(pwd)/artifacts/viewer-audit2}
export ANDROMEDA=${ANDROMEDA:-/usr/bin/andromeda}
source "$WT/tests/e2e/lib.sh"
VIEWER=${VIEWER:-/usr/bin/andromeda-viewer}
POINTER=$WT/compositor/build-debug/tests/pointer-client
APP=dev.andromeda.Viewer
rm -rf "$OUT"; mkdir -p "$OUT"
boot_headless 1

F=$RUNTIME/files
mkdir -p "$F/photos"
python3 -I - "$F" <<'PY'
import cairo, sys
d = sys.argv[1]
def doc(path, pages, outline):
    s = cairo.PDFSurface(path, 595, 842)
    c = cairo.Context(s)
    parents = {}
    for i in range(pages):
        h = outline[i] if i < len(outline) else f"Appendix {i}"
        if outline and i < len(outline):
            level = h.split(" ")[0].count(".")
            parent = parents.get(level - 1, cairo.PDF_OUTLINE_ROOT) if level else cairo.PDF_OUTLINE_ROOT
            parents[level] = s.add_outline(parent, h, f"page={i + 1}", 0)
        c.select_font_face("Serif"); c.set_font_size(22); c.move_to(60, 90); c.show_text(h)
        c.set_font_size(12)
        for j in range(30):
            c.move_to(60, 130 + j * 20)
            c.show_text("Input latency from the key press to the first frame fell to 14 ms." if j % 7 == 3
                        else "We measured every frame the compositor presented during a ten-minute session.")
        c.show_page()
    s.finish()
doc(f"{d}/Q3 performance review.pdf", 12, ["1 Summary", "1.1 Scope", "1.2 Method", "2 Results", "2.1 Frame time",
                                           "2.2 Input latency", "3 Next steps"])
doc(f"{d}/handbook.pdf", 400, [])
PY
for i in 1 2 3 4 5; do magick -seed $i -size 1600x1067 plasma: "$F/photos/IMG_000$i.jpg"; done

LOG=$OUT/viewer.log
mapped() { run "$ANDROMEDA" windows --json | jq -e "[.. | objects | select(.app_id? == \"$APP\")] | length > 0" > /dev/null; }
key() { run wtype "$@"; }
ptr() { run "$POINTER" 1280 720 "$@" > /dev/null; }
snap() { sleep "${2:-1}"; shot "$1"; run "$ANDROMEDA" windows --json > "$OUT/$1.windows.json"; echo "shot $1"; }
start() {
  run env DBUS_SESSION_BUS_ADDRESS="$BUS_ADDRESS" ANDROMEDA_LOG_LEVEL=debug "$VIEWER" "$@" >> "$LOG" 2>&1 &
  WAIT_S=10 wait_for "no Viewer window" mapped
}
stop() { pkill -f "^$VIEWER" || true; poll_for 5 bash -c "! pgrep -f '^$VIEWER'" || true; }

start "$F/Q3 performance review.pdf"; snap outline 3
run env DBUS_SESSION_BUS_ADDRESS="$BUS_ADDRESS" "$VIEWER" "$F/handbook.pdf" >> "$LOG" 2>&1 &
sleep 0.15; shot loading; echo shot loading
snap two-docs 3
key -M ctrl -k Tab -m ctrl; snap back-to-first 2
ptr move 700 300 pause 80 press 272 move 900 330 pause 80 release 272; snap selection 1
stop
start "$F/photos/IMG_0003.jpg"; snap image 3
ptr move 1200 400 pause 300; snap image-hover-right 1
ptr move 300 400 pause 300; snap image-hover-left 1
key -M ctrl -k equal -m ctrl -M ctrl -k equal -m ctrl; snap image-zoomed 2
stop
echo done
