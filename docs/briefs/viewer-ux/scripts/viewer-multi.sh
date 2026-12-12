#!/usr/bin/env bash
# Viewer audit: opening several files. CASE=cli (5 PDFs in one launch), files (5 launches at once, as Files does
# for a multi-selection), dup (the same file three times, then again later), mixed (2 PDFs + 3 photos in one launch),
# state (per-document page and search kept across switches, then close the active one).
set -euo pipefail
WT=$(cd "$(dirname "$0")/../../../.." && pwd -P)
OUT=${OUT:-$(pwd)/artifacts/viewer-multi/$CASE}
export ANDROMEDA=${ANDROMEDA:-/usr/bin/andromeda}
source "$WT/tests/e2e/lib.sh"
VIEWER=${VIEWER:-/usr/bin/andromeda-viewer}
POINTER=$WT/compositor/build-debug/tests/pointer-client
APP=dev.andromeda.Viewer
rm -rf "$OUT"; mkdir -p "$OUT"
boot_headless 1
F=$RUNTIME/files; mkdir -p "$F/photos"
python3 -I - "$F" <<'PY'
import cairo, sys
names = ["Q3 performance review", "lease-2026-signed", "invoice-0412", "board-minutes-november", "handbook-v7"]
for n in names:
    s = cairo.PDFSurface(f"{sys.argv[1]}/{n}.pdf", 595, 842); c = cairo.Context(s)
    for i in range(8):
        c.set_font_size(26); c.move_to(60, 90); c.show_text(f"{n} - page {i + 1}")
        c.set_font_size(12)
        for j in range(25):
            c.move_to(60, 130 + j * 22); c.show_text("Input latency fell to 14 ms." if j % 6 == 2 else "Body text of the page.")
        c.show_page()
    s.finish()
PY
for i in 1 2 3; do magick -seed $i -size 1600x1067 plasma: "$F/photos/IMG_000$i.jpg"; done
P=("$F/Q3 performance review.pdf" "$F/lease-2026-signed.pdf" "$F/invoice-0412.pdf" "$F/board-minutes-november.pdf" "$F/handbook-v7.pdf")

LOG=$OUT/viewer.log
windows() { run "$ANDROMEDA" windows --json | jq -c "[.. | objects | select(.app_id? == \"$APP\") | .title]"; }
count() { run "$ANDROMEDA" windows --json | jq "[.. | objects | select(.app_id? == \"$APP\")] | length"; }
mapped() { [ "$(count)" -gt 0 ]; }
open() { run env DBUS_SESSION_BUS_ADDRESS="$BUS_ADDRESS" ANDROMEDA_LOG_LEVEL=debug "$VIEWER" "$@" >> "$LOG" 2>&1 & }
key() { run wtype "$@"; }
action() { DBUS_SESSION_BUS_ADDRESS=$BUS_ADDRESS gdbus call --session -d "$APP" -o /dev/andromeda/Viewer \
  -m org.freedesktop.Application.ActivateAction "$1" "${2:-[]}" '{}' > /dev/null; }
snap() { sleep "${2:-1}"; shot "$1"; echo "$1: windows=$(count) titles=$(windows)" | tee -a "$OUT/result.txt"; }

case $CASE in
  cli) open "${P[@]}"; WAIT_S=10 wait_for "no window" mapped; snap cli 4
       run "$POINTER" 1280 720 move 120 300 pause 300 > /dev/null; snap cli-hover 1 ;;
  files) for p in "${P[@]}"; do open "$p"; done; WAIT_S=10 wait_for "no window" mapped; snap files 5
         pgrep -fa "^$VIEWER" | wc -l | sed 's/^/viewer processes: /' | tee -a "$OUT/result.txt" ;;
  dup) open "${P[0]}" "${P[0]}" "${P[0]}"; WAIT_S=10 wait_for "no window" mapped; snap dup 3
       open "${P[0]}"; snap dup-again 3 ;;
  mixed) open "${P[0]}" "$F/photos/IMG_0001.jpg" "${P[1]}" "$F/photos/IMG_0002.jpg" "$F/photos/IMG_0003.jpg"
         WAIT_S=10 wait_for "no window" mapped; snap mixed 4 ;;
  state) open "${P[0]}" "${P[1]}"; WAIT_S=10 wait_for "no window" mapped; sleep 2
         key -M ctrl -k Tab -m ctrl; sleep 1
         run "$POINTER" 1280 720 move 700 400 click 272 > /dev/null; sleep 0.5
         for _ in 1 2 3; do key -k Page_Down; sleep 0.7; done; snap state-paged 1
         action search "[<'latency'>]"; snap state-a 2
         key -M ctrl -k Tab -m ctrl; snap state-b 2
         key -M ctrl -k Tab -m ctrl; snap state-a-again 2
         key -M ctrl -k w -m ctrl; snap state-closed 2
         open "${P[2]}"; snap state-reopen 3 ;;
esac
pkill -f "^$VIEWER" || true
