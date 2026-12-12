#!/usr/bin/env bash
# Viewer audit: screenshot the installed Viewer in each state of the pick-C mockup at 1280x720.
set -euo pipefail
WT=$(cd "$(dirname "$0")/../../../.." && pwd -P)
OUT=${OUT:-$(pwd)/artifacts/viewer-audit}
export ANDROMEDA=${ANDROMEDA:-/usr/bin/andromeda}
source "$WT/tests/e2e/lib.sh"
VIEWER=${VIEWER:-/usr/bin/andromeda-viewer}
POINTER=$WT/compositor/build-debug/tests/pointer-client
APP=dev.andromeda.Viewer
rm -rf "$OUT"; mkdir -p "$OUT"
boot_headless 1

F=$RUNTIME/files
mkdir -p "$F/photos"
python3 -I - "$F/Q3 performance review.pdf" <<'PY'
import cairo, sys
s = cairo.PDFSurface(sys.argv[1], 595, 842)
c = cairo.Context(s)
heads = ["Summary", "1 Scope", "1.1 Method", "2 Results", "2.1 Frame time", "2.2 Input latency", "3 Next steps",
         "Appendix A", "Appendix B", "Appendix C", "Appendix D", "Appendix E"]
for i, h in enumerate(heads):
    c.select_font_face("Serif"); c.set_font_size(22); c.move_to(60, 90); c.show_text(h)
    c.set_font_size(12)
    for j in range(30):
        c.move_to(60, 130 + j * 20)
        c.show_text("Input latency from the key press to the first frame fell to 14 ms." if j % 7 == 3
                    else "We measured every frame the compositor presented during a ten-minute session.")
    c.show_page()
s.finish()
PY
gs -q -dNOPAUSE -dBATCH -sDEVICE=pdfwrite -sOwnerPassword=owner -sUserPassword=secret \
  -sOutputFile="$F/lease-2026-signed.pdf" "$F/Q3 performance review.pdf"
head -c 3000 /dev/urandom > "$F/broken.pdf"
cp "$F/Q3 performance review.pdf" "$F/a-very-long-file-name-for-the-quarterly-board-meeting-final-v7-reviewed-by-legal-and-finance.pdf"
for i in 1 2 3 4 5; do
  magick -size 1600x1067 "plasma:" -seed $i "$F/photos/IMG_000$i.jpg" 2>/dev/null || magick -size 1600x1067 gradient:blue-orange "$F/photos/IMG_000$i.jpg"
done

LOG=$OUT/viewer.log
mapped() { run "$ANDROMEDA" windows --json | jq -e "[.. | objects | select(.app_id? == \"$APP\")] | length > 0" > /dev/null; }
action() { DBUS_SESSION_BUS_ADDRESS=$BUS_ADDRESS gdbus call --session -d "$APP" -o /dev/andromeda/Viewer \
  -m org.freedesktop.Application.ActivateAction "$1" "${2:-[]}" '{}' > /dev/null; }
key() { run wtype "$@"; }
click() { run "$POINTER" 1280 720 move "$1" "$2" pause 80 click 272 > /dev/null; }
snap() { sleep "${2:-1}"; shot "$1"; echo "shot $1"; }
start() { # files...
  run env DBUS_SESSION_BUS_ADDRESS="$BUS_ADDRESS" ANDROMEDA_LOG_LEVEL=debug "$VIEWER" "$@" >> "$LOG" 2>&1 &
  WAIT_S=10 wait_for "no Viewer window" mapped
  run "$ANDROMEDA" msg maximize > /dev/null 2>&1 || true
}
stop() { pkill -f "^$VIEWER" || true; poll_for 5 bash -c "! pgrep -f '^$VIEWER'" || true; }

start; snap empty 2; stop
start "$F/Q3 performance review.pdf"; snap browse 3
key -k Next -k Next; snap page3 1
action search "[<'latency'>]"; snap results 2
key -k Return; snap results-next 1
key -k Escape; snap search-closed 1
action search "[<'zebrafish'>]"; snap noresults 2
key -k Escape
key -k F9; snap collapsed 2
key -k F9
key -k F11; snap immersive 2
key -k Escape; snap after-immersive 1
run env DBUS_SESSION_BUS_ADDRESS="$BUS_ADDRESS" "$VIEWER" "$F/lease-2026-signed.pdf" >> "$LOG" 2>&1 &
snap locked 2
key -s 50 wrong -k Return; snap wrong-password 2
stop
start "$F/broken.pdf"; snap error 3; stop
start "$F/a-very-long-file-name-for-the-quarterly-board-meeting-final-v7-reviewed-by-legal-and-finance.pdf"; snap longname 3; stop
start "$F/photos/IMG_0003.jpg"; snap image 3
key -k Right; snap image-next 2
stop
grep -iE "warn|error|fail" "$LOG" | sort | uniq -c | sort -rn | head -20 > "$OUT/log-problems.txt" || true
echo done
