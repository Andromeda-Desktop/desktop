#!/usr/bin/env bash
# Viewer crash isolation: CASE=alone (400-page PDF alone), tab-big (12-page, then 400-page as a tab),
# tab-small (12-page, then another 12-page as a tab). Prints "alive" or "crashed" 8 s after the second open.
set -euo pipefail
WT=$(cd "$(dirname "$0")/../../../.." && pwd -P)
OUT=${OUT:-$(pwd)/artifacts/viewer-crash-$CASE}
export ANDROMEDA=${ANDROMEDA:-/usr/bin/andromeda}
source "$WT/tests/e2e/lib.sh"
VIEWER=${VIEWER:-/usr/bin/andromeda-viewer}
APP=dev.andromeda.Viewer
rm -rf "$OUT"; mkdir -p "$OUT"
boot_headless 1
F=$RUNTIME/files; mkdir -p "$F"
python3 -I - "$F" <<'PY'
import cairo, sys
for name, pages in (("small.pdf", 12), ("small2.pdf", 12), ("big.pdf", 400)):
    s = cairo.PDFSurface(f"{sys.argv[1]}/{name}", 595, 842); c = cairo.Context(s)
    for i in range(pages):
        c.set_font_size(22); c.move_to(60, 90); c.show_text(f"Page {i + 1}"); c.show_page()
    s.finish()
s = cairo.PDFSurface(f"{sys.argv[1]}/outlined.pdf", 595, 842); c = cairo.Context(s)
heads = ["1 Summary", "1.1 Scope", "1.2 Method", "2 Results", "2.1 Frame time", "2.2 Input latency", "3 Next steps"]
parents = {}
for i in range(12):
    if i < len(heads):
        level = heads[i].split(" ")[0].count(".")
        parents[level] = s.add_outline(parents[level - 1] if level else cairo.PDF_OUTLINE_ROOT, heads[i], f"page={i + 1}", 0)
    c.set_font_size(22); c.move_to(60, 90); c.show_text(f"Chapter {i + 1}"); c.show_page()
s.finish()
PY
mapped() { run "$ANDROMEDA" windows --json | jq -e "[.. | objects | select(.app_id? == \"$APP\")] | length > 0" > /dev/null; }
open() { run env DBUS_SESSION_BUS_ADDRESS="$BUS_ADDRESS" "$VIEWER" "$1" >> "$OUT/viewer.log" 2>&1 & }
case $CASE in
  alone) open "$F/big.pdf" ;;
  tab-big) open "$F/small.pdf"; WAIT_S=10 wait_for "no window" mapped; sleep 2; open "$F/big.pdf" ;;
  tab-small) open "$F/small.pdf"; WAIT_S=10 wait_for "no window" mapped; sleep 2; open "$F/small2.pdf" ;;
  outline-small) open "$F/outlined.pdf"; WAIT_S=10 wait_for "no window" mapped; sleep 2; open "$F/small.pdf" ;;
  outline-big) open "$F/outlined.pdf"; WAIT_S=10 wait_for "no window" mapped; sleep 2; open "$F/big.pdf" ;;
esac
WAIT_S=10 wait_for "no window" mapped
sleep 8
if pgrep -f "^$VIEWER" > /dev/null && mapped; then echo "$CASE alive"; else echo "$CASE crashed"; fi
run grim "$OUT/end.png"
pkill -f "^$VIEWER" || true
