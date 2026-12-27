#!/usr/bin/env bash
# Viewer: a PDF is saved as a Word and as an Excel file, by keyboard.
# Fails when:
#   - Tab and Return in "Save a copy" do not pick Word or Excel, or Return does not save it,
#   - the lines of a paragraph are more than one paragraph in the Word file, or its words are pinned in boxes,
#   - the table, which goes on over two pages without lines around it, is not one sheet, or a figure is not a number,
#   - the page that is only a picture is not told, or the PDF itself changes.
# Writes viewer.log and the pictures 1-word.png and 2-excel.png to $OUT (default ./artifacts/viewer-word-excel).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/viewer-word-excel}
source "$(dirname "$0")/lib.sh"
VIEWER=${VIEWER:-$ROOT/apps/viewer/build/andromeda-viewer}
PREVIEW_HELPER=${PREVIEW_HELPER:-$ROOT/apps/viewer/build/subprojects/andromeda-preview/andromeda-preview-helper}
APP=dev.andromeda.Viewer
boot_headless 1

fail() { echo "FAIL: $*"; exit 1; }
COPIES=$RUNTIME/home/copies
FILE=$RUNTIME/home/docs/Shops.pdf
mkdir -p "$COPIES" "$(dirname "$FILE")"
# A paragraph and the first rows of a table, the other rows on the next page, and a page that is one grey picture.
python3 -I - "$FILE" <<'PY'
import sys
shops = [("Birgunj", "1,204.50"), ("Dharan", "980.00"), ("Hetauda", "2,41,300.00"), ("Itahari", "77.10"), ("Pokhara", "12,850.40")]
def text(x, y, size, words):
    return f"BT /F1 {size} Tf {x} {y} Td ({words}) Tj ET\n"
def table(rows, y):
    # Courier: every letter is 0.6 of its size wide, so the amounts end under each other.
    out = text(72, y, 10, "Shop") + text(400 - 6 * len("Amount"), y, 10, "Amount")
    for i, (shop, amount) in enumerate(rows):
        out += text(72, y - 16 * (i + 1), 10, shop) + text(400 - 6 * len(amount), y - 16 * (i + 1), 10, amount)
    return out
lines = ["The shops of the valley sold more in the spring than in the whole", "of the year before it, and most of them say that the new road is", "what brought people to them."]
first = "".join(text(72, 720 - 14 * i, 11, line) for i, line in enumerate(lines)) + table(shops[:3], 640)
pages = [first.encode(), table(shops[3:], 720).encode(), b"q 595 0 0 842 0 0 cm /I1 Do Q\n"]
objects = [b"<< /Type /Catalog /Pages 2 0 R >>", b"<< /Type /Pages /Count 3 /Kids [5 0 R 6 0 R 7 0 R] >>",
           b"<< /Type /Font /Subtype /Type1 /BaseFont /Courier /Encoding /WinAnsiEncoding >>",
           b"<< /Type /XObject /Subtype /Image /Width 2 /Height 2 /ColorSpace /DeviceGray /BitsPerComponent 8 /Length 4 >>\nstream\n\xc0\xc4\xc8\xcc\nendstream"]
objects += [f"<< /Type /Page /Parent 2 0 R /MediaBox [0 0 595 842] /Contents {8 + i} 0 R /Resources << /Font << /F1 3 0 R >> /XObject << /I1 4 0 R >> >> >>".encode() for i in range(3)]
objects += [f"<< /Length {len(p)} >>\nstream\n".encode() + p + b"endstream" for p in pages]
out, at = b"%PDF-1.6\n", []
for i, body in enumerate(objects):
    at.append(len(out))
    out += f"{i + 1} 0 obj\n".encode() + body + b"\nendobj\n"
where = len(out)
out += f"xref\n0 {len(at) + 1}\n0000000000 65535 f \n".encode() + b"".join(b"%010d 00000 n \n" % a for a in at)
out += f"trailer\n<< /Size {len(at) + 1} /Root 1 0 R >>\nstartxref\n{where}\n%%EOF\n".encode()
open(sys.argv[1], "wb").write(out)
PY
before=$(sha256sum < "$FILE")

bus_info=$(dbus-daemon --config-file="$ROOT/tests/e2e/private-bus.conf" --fork --print-address=1 --print-pid=1)
BUS=$(sed -n 1p <<< "$bus_info")
BUS_PID=$(sed -n 2p <<< "$bus_info")
trap 'kill "$BUS_PID" 2> /dev/null || true; kill $(jobs -p) 2> /dev/null || true; wait 2> /dev/null; rm_runtime' EXIT
DBUS_SESSION_BUS_ADDRESS=$BUS python3 "$ROOT/tests/e2e/mock_save_portal.py" "$COPIES" > "$OUT/portal.log" 2>&1 &
WAIT_S=8
wait_for "the mock portal did not start" grep -q ready "$OUT/portal.log"
mapped() { run "$ANDROMEDA" windows --json | jq -e "[.. | objects | select(.app_id? == \"$APP\")] | length > 0" > /dev/null; }
logged() { grep -q "$1" "$OUT/viewer.log"; }
action() {
  DBUS_SESSION_BUS_ADDRESS=$BUS gdbus call --session -d "$APP" -o /dev/andromeda/Viewer \
    -m org.freedesktop.Application.ActivateAction "$1" "[]" '{}' > /dev/null
}
run env DBUS_SESSION_BUS_ADDRESS="$BUS" ANDROMEDA_PREVIEW_HELPER="$PREVIEW_HELPER" ANDROMEDA_LOG_LEVEL=debug \
  "$VIEWER" "$FILE" > "$OUT/viewer.log" 2>&1 &
wait_for "no Viewer window" mapped
wait_for "page 1 was not rendered" logged "shown pdf page 1"

# save_as TABS PICTURE: picks the kind that many Tabs after Save, which holds the keyboard.
save_as() {
  action file.save-copy
  sleep 1.5
  # shellcheck disable=SC2046 # one word for each key
  run wtype -s 500 $(printf -- '-k Tab -s 100 %.0s' $(seq "$1")) -k Return -s 900
  run grim "$OUT/$2"
  run wtype -s 500 -k Return -s 300
}
save_as 3 1-word.png
wait_for "there is no Word file" test -s "$COPIES/Shops.docx"
wait_for "the page that is a picture was not told" logged "1 places to look at"
save_as 4 2-excel.png
wait_for "there is no Excel file" test -s "$COPIES/Shops.xlsx"

python3 -I - "$COPIES/Shops.docx" "$COPIES/Shops.xlsx" <<'PY' || fail "see above"
import re, sys, zipfile
word, excel = (zipfile.ZipFile(p) for p in sys.argv[1:])
body = word.read("word/document.xml").decode()
paragraphs = ["".join(re.findall(r"<w:t[ >][^<]*", p)) for p in body.split("</w:p>")]
paragraphs = [re.sub(r"<w:t( [^>]*)?>", "", p) for p in paragraphs]
if not any(p.startswith("The shops") and "whole of the year" in p and p.endswith("to them.") for p in paragraphs):
    sys.exit(f"the paragraph is not one: {paragraphs}")
if "txbx" in body:
    sys.exit("words are pinned in boxes")
sheets = [n for n in excel.namelist() if n.startswith("xl/worksheets/sheet")]
if len(sheets) != 1:
    sys.exit(f"the table is on {sheets}")
numbers = [float(v) for v in re.findall(r"<c r=\"B\d+\" s=\"\d+\"><v>([^<]*)", excel.read(sheets[0]).decode())]
if numbers != [1204.5, 980, 241300, 77.1, 12850.4]:
    sys.exit(f"the amounts are {numbers}")
PY
[[ $(sha256sum < "$FILE") == "$before" ]] || fail "the PDF was changed"
echo "PASS a PDF is saved as a Word and an Excel file by keyboard"
