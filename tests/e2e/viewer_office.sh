#!/usr/bin/env bash
# Viewer: a Word, Excel or PowerPoint file becomes a PDF beside it and opens. A stand-in for LibreOffice makes it.
# Fails when:
#   - no PDF comes beside the file, under its name, or the file itself changes,
#   - a name with quotes, brackets and other scripts reaches LibreOffice as anything but that file,
#   - opening it again makes a second PDF of it,
#   - a file with a password opens with a wrong one, or its PDF stays behind in the cache,
#   - in Pages, a Word file that is chosen does not go in as its pages.
# Writes viewer.log and the pictures 1-office.png and 2-locked.png to $OUT (default ./artifacts/viewer-office).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/viewer-office}
source "$(dirname "$0")/lib.sh"
VIEWER=${VIEWER:-$ROOT/apps/viewer/build/andromeda-viewer}
PREVIEW_HELPER=${PREVIEW_HELPER:-$ROOT/apps/viewer/build/subprojects/andromeda-preview/andromeda-preview-helper}
APP=dev.andromeda.Viewer
boot_headless 1

fail() { echo "FAIL: $*"; exit 1; }
DOCS=$RUNTIME/home/docs
SHEET="$DOCS/Shops \"North\", 100% (आशा) #2.xlsx"
LETTER=$DOCS/Letter.docx
LOCKED=$DOCS/Locked.docx
mkdir -p "$DOCS" "$RUNTIME/bin"
echo sheet > "$SHEET"
echo letter > "$LETTER"
# A file with a password is a list of streams inside.
python3 -I - "$LOCKED" <<'PY'
import sys
head = b"\xd0\xcf\x11\xe0\xa1\xb1\x1a\xe1" + bytes(22) + b"\x09\x00" + bytes(16) + b"\x01\x00\x00\x00" + bytes(460)
open(sys.argv[1], "wb").write(head + bytes(512) + "EncryptedPackage".encode("utf-16-le") + bytes(4064))
PY
# Reads the call as LibreOffice does: one layer of escapes goes before the words between the quotes are taken.
cat > "$RUNTIME/bin/soffice" <<'PY'
#!/usr/bin/env python3
import os, re, sys
from urllib.parse import unquote
folder = unquote(next(a for a in sys.argv if a.startswith("-env:UserInstallation=")).split("file://", 1)[1])
basic = folder + "/user/basic/Standard"
if "--terminate_after_init" in sys.argv:
    os.makedirs(basic)
    open(basic + "/script.xlb", "w").close()
    sys.exit()
call = unquote(next(a for a in sys.argv if a.startswith("macro:")))
source, target = (unquote(a.removeprefix("file://")) for a in re.fullmatch(r'macro:///Standard\.Module1\.Make\("([^"]*)","([^"]*)"\)', call).groups())
print(source, file=open(folder + "/office.log", "a")) # its sandbox shows it no other folder it may write to
if "Sub Make(" not in open(basic + "/Module1.xba").read() or not os.path.exists(source):
    sys.exit(1)
if "Locked" in source and os.environ.get("ANDROMEDA_OFFICE_PASSWORD") != "right":
    sys.exit(1)
widths = [500, 510] if "Letter" in source else [400]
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
open(target, "wb").write(out)
PY
chmod +x "$RUNTIME/bin/soffice"

bus_info=$(dbus-daemon --config-file="$ROOT/tests/e2e/private-bus.conf" --fork --print-address=1 --print-pid=1)
BUS=$(sed -n 1p <<< "$bus_info")
BUS_PID=$(sed -n 2p <<< "$bus_info")
trap 'kill "$BUS_PID" 2> /dev/null || true; kill $(jobs -p) 2> /dev/null || true; wait 2> /dev/null; rm_runtime' EXIT
DBUS_SESSION_BUS_ADDRESS=$BUS python3 "$ROOT/tests/e2e/mock_save_portal.py" "$RUNTIME/home" "$LETTER" > "$OUT/portal.log" 2>&1 &
WAIT_S=8
wait_for "the mock portal did not start" grep -q ready "$OUT/portal.log"
mapped() { run "$ANDROMEDA" windows --json | jq -e "[.. | objects | select(.app_id? == \"$APP\")] | length > 0" > /dev/null; }
logged() { grep -q "$1" "$OUT/viewer.log"; }
times() { [[ $(grep -c "$1" "$OUT/viewer.log") == "$2" ]]; }
action() {
  DBUS_SESSION_BUS_ADDRESS=$BUS gdbus call --session -d "$APP" -o /dev/andromeda/Viewer \
    -m org.freedesktop.Application.ActivateAction "$1" "[]" '{}' > /dev/null
}
viewer() {
  run env PATH="$RUNTIME/bin:$PATH" XDG_CACHE_HOME="$RUNTIME/cache" DBUS_SESSION_BUS_ADDRESS="$BUS" \
    ANDROMEDA_PREVIEW_HELPER="$PREVIEW_HELPER" ANDROMEDA_LOG_LEVEL=debug "$VIEWER" "$1"
}
OFFICE_LOG=$RUNTIME/cache/andromeda/preview-office/profile/office.log
viewer "$SHEET" > "$OUT/viewer.log" 2>&1 &
wait_for "no Viewer window" mapped
wait_for "the PDF of the sheet does not show" logged "shown pdf page 1"
sleep 0.7
run grim "$OUT/1-office.png"
[[ $(cat "$OFFICE_LOG") == "$SHEET" ]] || fail "LibreOffice was given $(cat "$OFFICE_LOG")"
[[ -s ${SHEET%.xlsx}.pdf && $(cat "$SHEET") == sheet ]] || fail "beside the sheet are: $(ls "$DOCS")"

# Its PDF is newer than it: that opens, and none is made.
viewer "$SHEET" > /dev/null 2>&1
wait_for "the PDF that was there did not open" logged "was there"
[[ $(wc -l < "$OFFICE_LOG") == 1 && $(ls "$DOCS"/*.pdf | wc -l) == 1 ]] || fail "a second PDF was made"
sleep 0.5
times "opened pdf" 1 || fail "the PDF is open twice"

# Pages: a Word file goes in as its two pages.
action tool.pages
sleep 0.7
action pages.add
wait_for "the Word file did not go in as its pages" logged "the document has 3 pages now"
[[ ! -e $DOCS/Letter.pdf ]] || fail "a PDF was left beside a file whose pages were only added"

viewer "$LOCKED" > /dev/null 2>&1
sleep 1
run grim "$OUT/2-locked.png"
run wtype -s 300 wrong -k Return
wait_for "the wrong password was not tried" eval '[[ $(grep -c Locked "$OFFICE_LOG") == 1 ]]'
sleep 0.7
[[ ! -e $DOCS/Locked.pdf ]] || fail "the file opened with a wrong password"
run wtype -s 300 right -k Return
wait_for "no PDF of the file with a password" test -s "$DOCS/Locked.pdf"
wait_for "it was not opened" times "opened pdf" 2
[[ $(ls "$RUNTIME/cache/andromeda/preview-office"/*.pdf | wc -l) == 2 ]] || fail "in the cache are: $(ls "$RUNTIME/cache/andromeda/preview-office")"
echo "PASS Word and Excel files become PDFs beside them, with a password too, and go between pages"
