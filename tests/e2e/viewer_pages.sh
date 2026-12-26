#!/usr/bin/env bash
# Viewer: pages are put in another order, taken out, joined from another file and saved, by keyboard.
# Fails when:
#   - Alt and an arrow do not carry the chosen page along, or it is no longer chosen after that,
#   - a page that was taken out does not come back with undo,
#   - the pages of a file that is chosen do not come in, in their order,
#   - a turned page is not the same page any more,
#   - the saved file has other pages than the window showed,
#   - splitting it does not write a file for each part, or changes the document.
# Writes viewer.log and the pictures 1-pages.png and 2-split.png to $OUT (default ./artifacts/viewer-pages).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/viewer-pages}
source "$(dirname "$0")/lib.sh"
VIEWER=${VIEWER:-$ROOT/apps/viewer/build/andromeda-viewer}
PREVIEW_HELPER=${PREVIEW_HELPER:-$ROOT/apps/viewer/build/subprojects/andromeda-preview/andromeda-preview-helper}
APP=dev.andromeda.Viewer
boot_headless 1

fail() { echo "FAIL: $*"; exit 1; }
FILE=$RUNTIME/home/docs/Guide.pdf
OTHER=$RUNTIME/home/docs/Maps.pdf
LAST=$RUNTIME/home/docs/Notes.pdf
mkdir -p "$(dirname "$FILE")"
# Each page has a width of its own, by which it is known in the saved file.
python3 -I - "$FILE" 400 410 420 "$OTHER" 500 510 "$LAST" 520 <<'PY'
import sys
files, args = {}, sys.argv[1:]
for a in args:
    if a.isdigit():
        files[path].append(a)
    else:
        path = a
        files[path] = []
for path, widths in files.items():
    kids = " ".join(f"{i + 3} 0 R" for i in range(len(widths)))
    objects = ["<< /Type /Catalog /Pages 2 0 R >>", f"<< /Type /Pages /Count {len(widths)} /Kids [{kids}] >>"]
    objects += [f"<< /Type /Page /Parent 2 0 R /MediaBox [0 0 {w} 600] /Resources << >> >>" for w in widths]
    out, at = b"%PDF-1.6\n", []
    for i, body in enumerate(objects):
        at.append(len(out))
        out += f"{i + 1} 0 obj\n{body}\nendobj\n".encode()
    table = len(out)
    out += f"xref\n0 {len(at) + 1}\n0000000000 65535 f \n".encode() + b"".join(b"%010d 00000 n \n" % a for a in at)
    out += f"trailer\n<< /Size {len(at) + 1} /Root 1 0 R >>\nstartxref\n{table}\n%%EOF\n".encode()
    open(path, "wb").write(out)
PY
# The widths of a file's pages in their order, a turned one with a star. What was changed last stands last.
widths() {
  python3 -I - "$1" <<'PY'
import re, sys
data = open(sys.argv[1], "rb").read().decode("latin-1")
objects = {int(m[1]): m[2] for m in re.finditer(r"(?:^|\n)(\d+) 0 obj\s*(.*?)\s*endobj", data, re.S)}
def pages(number):
    body = objects[number]
    kids = re.search(r"/Kids\s*\[(.*?)\]", body, re.S)
    if kids:
        return [p for kid in re.findall(r"(\d+) 0 R", kids[1]) for p in pages(int(kid))]
    return [re.search(r"/MediaBox\s*\[\s*0 0 (\d+)", body)[1] + ("*" if "/Rotate 90" in body else "")]
root = int(re.findall(r"/Root (\d+) 0 R", data)[-1])
print(*pages(int(re.search(r"/Pages (\d+) 0 R", objects[root])[1])))
PY
}

bus_info=$(dbus-daemon --config-file="$ROOT/tests/e2e/private-bus.conf" --fork --print-address=1 --print-pid=1)
BUS=$(sed -n 1p <<< "$bus_info")
BUS_PID=$(sed -n 2p <<< "$bus_info")
trap 'kill "$BUS_PID" 2> /dev/null || true; kill $(jobs -p) 2> /dev/null || true; wait 2> /dev/null; rm_runtime' EXIT
DBUS_SESSION_BUS_ADDRESS=$BUS python3 "$ROOT/tests/e2e/mock_save_portal.py" "$RUNTIME/home" "$OTHER" "$LAST" > "$OUT/portal.log" 2>&1 &
WAIT_S=5
wait_for "the mock portal did not start" grep -q ready "$OUT/portal.log"
mapped() { run "$ANDROMEDA" windows --json | jq -e "[.. | objects | select(.app_id? == \"$APP\")] | length > 0" > /dev/null; }
logged() { grep -q "$1" "$OUT/viewer.log"; }
changed() { [[ $(grep -c "the document has .* pages now" "$OUT/viewer.log") == "$1" ]]; }
newest() { [[ $(grep -o "the document has [0-9]* pages now" "$OUT/viewer.log" | tail -1) == "the document has $1 pages now" ]]; }
action() {
  DBUS_SESSION_BUS_ADDRESS=$BUS gdbus call --session -d "$APP" -o /dev/andromeda/Viewer \
    -m org.freedesktop.Application.ActivateAction "$1" "[]" '{}' > /dev/null
}
run env DBUS_SESSION_BUS_ADDRESS="$BUS" ANDROMEDA_PREVIEW_HELPER="$PREVIEW_HELPER" ANDROMEDA_LOG_LEVEL=debug \
  "$VIEWER" "$FILE" > "$OUT/viewer.log" 2>&1 &
wait_for "no Viewer window" mapped
wait_for "page 1 was not rendered" logged "shown pdf page 1"

action tool.pages
sleep 0.7
run wtype -k Home -s 100 -M alt -k Right -m alt # 410 400 420
wait_for "the first page did not move" changed 1
sleep 0.3
run wtype -M alt -k Right -m alt # 410 420 400: it is still the chosen one
wait_for "the moved page was not chosen any more" changed 2
sleep 0.3
run wtype -k Delete
wait_for "the page was not taken out" newest 2
action edit.undo
wait_for "undo did not bring the page back" newest 3
sleep 0.3
action pages.add # 410 420 400 500 510 520: behind the chosen one, or at the end, and chosen
wait_for "the pages of the other files did not come" newest 6
sleep 0.5
action view.turn-right
wait_for "the new pages were not turned" changed 7
sleep 0.5
run grim "$OUT/1-pages.png"
action file.save
saved() { [[ $(widths "$FILE") == "410 420 400 500* 510* 520*" ]]; }
wait_for "the saved pages are $(widths "$FILE")" saved
# A file from each page that is still chosen, and one of those before them: the document stays as it is.
action pages.split
sleep 1
run grim "$OUT/2-split.png"
run wtype -k Return
split() { [[ $(for f in "${FILE%.pdf}"/*.pdf; do widths "$f"; done | sort | tr '\n' ' ') == "410 420 400 500* 510* 520* " ]]; }
wait_for "the files it was to be split into are not there" split
saved || fail "the document changed with the split"
echo "PASS pages are ordered, taken out, joined, turned, saved and split into files"
