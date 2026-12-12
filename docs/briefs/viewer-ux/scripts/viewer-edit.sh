#!/usr/bin/env bash
# Viewer audit: text selection and copy, the annotation tools, undo, close with unsaved edits, save, split panes.
# CASE=select | annotate | sign | split. Coordinates assume the 1280x720 headless output and the window's first size.
set -euo pipefail
WT=$(cd "$(dirname "$0")/../../../.." && pwd -P)
OUT=${OUT:-$(pwd)/artifacts/viewer-edit/$CASE}
export ANDROMEDA=${ANDROMEDA:-/usr/bin/andromeda}
source "$WT/tests/e2e/lib.sh"
VIEWER=${VIEWER:-/usr/bin/andromeda-viewer}
POINTER=$WT/compositor/build-debug/tests/pointer-client
APP=dev.andromeda.Viewer
rm -rf "$OUT"; mkdir -p "$OUT"
boot_headless 1
F=$RUNTIME/files; mkdir -p "$F"
python3 -I - "$F" <<'PY'
import cairo, sys
for n in ("report", "lease"):
    s = cairo.PDFSurface(f"{sys.argv[1]}/{n}.pdf", 595, 842); c = cairo.Context(s)
    for i in range(6):
        c.select_font_face("Sans"); c.set_font_size(26); c.move_to(60, 90); c.show_text(f"{n} page {i + 1}")
        c.set_font_size(12)
        for j in range(25):
            c.move_to(60, 130 + j * 22)
            c.show_text("Input latency fell from 21 ms to 14 ms after the scene graph change." if j % 6 == 2
                        else "Body text of the page, line %d, with a few more words to fill it." % (j + 1))
        c.show_page()
    s.finish()
PY
LOG=$OUT/viewer.log
mapped() { run "$ANDROMEDA" windows --json | jq -e "[.. | objects | select(.app_id? == \"$APP\")] | length > 0" > /dev/null; }
open() { run env DBUS_SESSION_BUS_ADDRESS="$BUS_ADDRESS" ANDROMEDA_LOG_LEVEL=debug "$VIEWER" "$@" >> "$LOG" 2>&1 & }
key() { run wtype "$@"; }
ptr() { run "$POINTER" 1280 720 "$@" > /dev/null; }
snap() { sleep "${2:-1}"; shot "$1"; echo "shot $1" | tee -a "$OUT/result.txt"; }
note() { echo "$*" | tee -a "$OUT/result.txt"; }
clip() { timeout 3 env -u DISPLAY HOME="$RUNTIME/home" XDG_RUNTIME_DIR="$RUNTIME" WAYLAND_DISPLAY=wayland-0 wl-paste -n 2>&1 || echo "(no clipboard)"; }
# Header tools, measured on the first-size window: select text, highlight, note, draw, sign.
TOOL_X=(883 916 948 980 1012); TOOL_Y=40

case $CASE in
  select)
    open "$F/report.pdf"; WAIT_S=10 wait_for "no window" mapped; snap start 2
    ptr move 436 244 pause 80 press 272 move 500 270 pause 50 move 600 303 pause 80 release 272; snap drag 1
    key -M ctrl -k c -m ctrl; sleep 0.5; note "clipboard after drag: $(clip | head -c 300)"
    ptr move 470 273 pause 50 click 272 pause 60 click 272; snap double-click 1
    key -M ctrl -k c -m ctrl; sleep 0.5; note "clipboard after double-click: $(clip | head -c 200)"
    ptr move 470 273 pause 50 click 272 pause 60 click 272 pause 60 click 272; snap triple-click 1
    key -M ctrl -k c -m ctrl; sleep 0.5; note "clipboard after triple-click: $(clip | head -c 200)"
    key -M ctrl -k a -m ctrl; snap select-all 1
    ptr move 520 273 pause 50 click 273 pause 300; snap right-click 1
    key -k Escape ;;
  annotate)
    open "$F/report.pdf"; WAIT_S=10 wait_for "no window" mapped; sleep 2
    ptr move ${TOOL_X[1]} $TOOL_Y pause 400; snap tool-tooltip 1
    ptr click 272; ptr move 436 273 pause 80 press 272 move 600 275 pause 80 release 272; snap highlight 1
    ptr move ${TOOL_X[2]} $TOOL_Y pause 50 click 272 pause 50 move 700 400 pause 50 click 272; snap note-open 1
    key -s 30 "Check this number" -k Return; snap note-added 1
    ptr move ${TOOL_X[3]} $TOOL_Y pause 50 click 272 pause 50 move 450 450 press 272 move 500 470 pause 30 move 560 440 pause 30 move 620 480 release 272; snap draw 1
    ptr move ${TOOL_X[4]} $TOOL_Y pause 50 click 272 pause 50 move 700 550 click 272; snap sign-pad 1
    ptr move 560 380 press 272 move 600 340 pause 30 move 640 400 pause 30 move 700 350 release 272; snap sign-drawn 1
    key -k Escape; snap sign-escaped 1
    key -M ctrl -k z -m ctrl; snap undo 1
    key -M ctrl -k w -m ctrl; snap close-unsaved 1
    key -k Escape; sleep 0.5
    before=$(stat -c %s "$F/report.pdf"); key -M ctrl -k s -m ctrl; snap saved 2
    note "size before save $before, after $(stat -c %s "$F/report.pdf")"
    ls "$F" | tee -a "$OUT/result.txt" ;;
  sign)
    open "$F/report.pdf"; WAIT_S=10 wait_for "no window" mapped; sleep 2
    ptr move ${TOOL_X[4]} $TOOL_Y pause 50 click 272 pause 50 move 700 550 click 272; sleep 1
    moves=(); for x in $(seq 560 4 760); do moves+=(move $x $(( 380 + (x % 40) - 20 )) pause 8); done
    ptr move 560 380 press 272 "${moves[@]}" release 272; snap sign-smooth 1
    moves=(); for x in $(seq 560 2 640); do moves+=(move $x $(( 400 + (x - 560) / 2 ))); done
    ptr move 560 400 press 272 "${moves[@]}" release 272; snap sign-fast 1 ;;
  split)
    open "$F/report.pdf" "$F/lease.pdf"; WAIT_S=10 wait_for "no window" mapped; snap two 2
    ptr move 150 54 pause 50 mod ctrl click 272 mod none; snap ctrl-click-row 2
    ptr move 150 54 pause 50 click 273 pause 300; snap row-menu 1
    key -k Escape
    ptr move 800 400 pause 50 click 272; key -M ctrl -k equal -m ctrl; snap split-zoom 1
    ptr move 150 90 pause 50 press 272 move 400 300 pause 80 move 900 400 pause 300; snap row-drag 1
    ptr release 272; snap row-dropped 1
    key -M ctrl -k w -m ctrl; snap split-close 1 ;;
esac
pkill -f "^$VIEWER" || true
