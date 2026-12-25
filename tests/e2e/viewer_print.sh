#!/usr/bin/env bash
# Viewer: Print hands the open PDF to the system print dialog (the Print portal, here mock_print_portal.py).
# Drives the app through org.freedesktop.Application.ActivateAction ("file.print"). Fails when:
#   - no Viewer window maps, or page 1 is not rendered ("shown pdf page 1"),
#   - the portal is not asked, or without the app's window or the document's name,
#   - the document it gets is not the open one, byte for byte.
# Writes viewer.log, print.log and viewer-print.png (the toolbar with the print button) to $OUT
# (default ./artifacts/viewer-print).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/viewer-print}
source "$(dirname "$0")/lib.sh"
VIEWER=${VIEWER:-$ROOT/apps/viewer/build/andromeda-viewer}
PREVIEW_HELPER=${PREVIEW_HELPER:-$ROOT/apps/viewer/build/subprojects/andromeda-preview/andromeda-preview-helper}
APP=dev.andromeda.Viewer
boot_headless 1

fail() { echo "FAIL: $*"; exit 1; }
mkdir -p "$RUNTIME/files"
python3 -I - "$RUNTIME/files/Trail guide.pdf" <<'PY'
import cairo, sys
s = cairo.PDFSurface(sys.argv[1], 595, 842)
c = cairo.Context(s)
for text in ["Over the pass", "Times to plan for"]:
    c.set_font_size(28); c.move_to(72, 144); c.show_text(text); c.show_page()
s.finish()
PY

bus_info=$(dbus-daemon --config-file="$ROOT/tests/e2e/private-bus.conf" --fork --print-address=1 --print-pid=1)
BUS=$(sed -n 1p <<< "$bus_info")
BUS_PID=$(sed -n 2p <<< "$bus_info")
trap 'kill "$BUS_PID" 2> /dev/null || true; kill $(jobs -p) 2> /dev/null || true; wait 2> /dev/null; rm_runtime' EXIT
rm -f "$OUT/print.log" "$OUT"/print-*.pdf
DBUS_SESSION_BUS_ADDRESS=$BUS python3 "$ROOT/tests/e2e/mock_print_portal.py" "$OUT" > "$OUT/portal.log" 2>&1 &
WAIT_S=5
wait_for "the mock portal did not start" grep -q ready "$OUT/portal.log"
run env DBUS_SESSION_BUS_ADDRESS="$BUS" ANDROMEDA_PREVIEW_HELPER="$PREVIEW_HELPER" ANDROMEDA_LOG_LEVEL=debug \
  "$VIEWER" "$RUNTIME/files/Trail guide.pdf" > "$OUT/viewer.log" 2>&1 &

logged() { grep -q "$1" "$OUT/viewer.log"; }
mapped() { run "$ANDROMEDA" windows --json | jq -e "[.. | objects | select(.app_id? == \"$APP\")] | length > 0" > /dev/null; }
wait_for "no Viewer window" mapped
wait_for "page 1 was not rendered" logged "shown pdf page 1"
DBUS_SESSION_BUS_ADDRESS=$BUS gdbus call --session -d "$APP" -o /dev/andromeda/Viewer \
  -m org.freedesktop.Application.ActivateAction file.print '[]' '{}' > /dev/null
wait_for "the portal was not asked to print" grep -qs '^Print ' "$OUT/print.log"
grep -Eq '^Print wayland:[^ ]+ Trail guide\.pdf$' "$OUT/print.log" || fail "asked with: $(cat "$OUT/print.log")"
cmp "$RUNTIME/files/Trail guide.pdf" "$OUT/print-1.pdf" || fail "the portal got another document"
run "$ANDROMEDA" settle > /dev/null
run grim "$OUT/viewer-print.png"
echo PASS
