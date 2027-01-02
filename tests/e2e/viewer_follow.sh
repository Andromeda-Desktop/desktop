#!/usr/bin/env bash
# Viewer: a file that another program writes shows its new content by itself, unless changes are unsaved.
# Fails when:
#   - a PDF renamed or written over the open one is not read again, or the view leaves its place,
#   - half a PDF takes the place of the pages,
#   - a PDF with unsaved changes is read again, or the question about the other version does not come by itself,
#   - a picture written over the open one is not shown,
#   - a new version of a PDF with a password is not opened with the one given, or its prompt does not come when
#     that one no longer fits, or a password is written anywhere,
#   - an open search is not run again on the new version, or loses its current match.
# Writes viewer-*.log and the picture 1-read-again.png to $OUT (default ./artifacts/viewer-follow).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/viewer-follow}
source "$(dirname "$0")/lib.sh"
VIEWER=${VIEWER:-$ROOT/apps/viewer/build/andromeda-viewer}
PREVIEW_HELPER=${PREVIEW_HELPER:-$ROOT/apps/viewer/build/subprojects/andromeda-preview/andromeda-preview-helper}
APP=dev.andromeda.Viewer
boot_headless 1

fail() { echo "FAIL: $*"; exit 1; }
DOCS=$RUNTIME/home/docs
NEW=$RUNTIME/home/new
FILE=$DOCS/Book.pdf
PICTURE=$DOCS/Picture.png
NOTES=$DOCS/Notes.pdf
mkdir -p "$DOCS" "$NEW"
pdf() { # file edition pages
  python3 -I - "$1" "$2" "$3" <<'PY'
import cairo, sys
s = cairo.PDFSurface(sys.argv[1], 595, 842)
c = cairo.Context(s)
for page, name in enumerate(["one", "two", "three", "four"][: int(sys.argv[3])]):
    c.set_font_size(30); c.move_to(72, 90); c.show_text(f"Chapter {name}, {sys.argv[2]}")
    c.set_font_size(15)
    for i in range(33):
        c.move_to(72, 130 + i * 21); c.show_text("The trail leaves the road at the stone arch and drops to the river.")
    c.show_page()
s.finish()
PY
}
locked() { # file password edition: three pages behind a password, five lines with "trail" on each
  python3 -I - "$1" "$2" "$3" <<'PY'
import hashlib, sys
path, password, edition = sys.argv[1:]
PAD = bytes.fromhex("28bf4e5e4e758a4164004e56fffa01082e2e00b6d0683e802f0ca9fe6453697a")
def rc4(key, data):
    s, j = list(range(256)), 0
    for i in range(256):
        j = (j + s[i] + key[i % len(key)]) & 255
        s[i], s[j] = s[j], s[i]
    out, i, j = bytearray(), 0, 0
    for byte in data:
        i = (i + 1) & 255
        j = (j + s[i]) & 255
        s[i], s[j] = s[j], s[i]
        out.append(byte ^ s[(s[i] + s[j]) & 255])
    return bytes(out)
def md5(data):
    return hashlib.md5(data).digest()
user = (password.encode() + PAD)[:32]
owner = rc4(md5((b"owner" + PAD)[:32])[:5], user)
key = md5(user + owner + (-4).to_bytes(4, "little", signed=True) + bytes(16))[:5]
objects = {1: b"<< /Type /Catalog /Pages 2 0 R >>", 2: b"<< /Type /Pages /Count 3 /Kids [3 0 R 4 0 R 5 0 R] >>",
           9: b"<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>",
           10: b"<< /Filter /Standard /V 1 /R 2 /P -4 /O <%s> /U <%s> >>" % (owner.hex().encode(), rc4(key, PAD).hex().encode())}
for i in range(3):
    objects[3 + i] = b"<< /Type /Page /Parent 2 0 R /MediaBox [0 0 595 842] /Resources << /Font << /F 9 0 R >> >> /Contents %d 0 R >>" % (6 + i)
    text = [f"Page {i + 1}, {edition}"] + ["The trail leaves the road."] * 5
    draw = "".join(f"BT /F 18 Tf 72 {760 - 40 * n} Td ({line}) Tj ET\n" for n, line in enumerate(text)).encode()
    sealed = rc4(md5(key + (6 + i).to_bytes(3, "little") + bytes(2))[:10], draw)
    objects[6 + i] = b"<< /Length %d >>\nstream\n%s\nendstream" % (len(sealed), sealed)
out, at = b"%PDF-1.4\n", {}
for number, body in sorted(objects.items()):
    at[number] = len(out)
    out += b"%d 0 obj\n%s\nendobj\n" % (number, body)
table = len(out)
out += b"xref\n0 11\n0000000000 65535 f \n" + b"".join(b"%010d 00000 n \n" % at[n] for n in range(1, 11))
zero = b"00" * 16
out += b"trailer\n<< /Size 11 /Root 1 0 R /Encrypt 10 0 R /ID [<%s> <%s>] >>\nstartxref\n%d\n%%%%EOF\n" % (zero, zero, table)
open(path, "wb").write(out)
PY
}
png() { # file width height
  python3 -I -c 'import cairo, sys
s = cairo.ImageSurface(cairo.FORMAT_RGB24, int(sys.argv[2]), int(sys.argv[3]))
s.write_to_png(sys.argv[1])' "$1" "$2" "$3"
}
pdf "$FILE" "first edition" 3

bus_info=$(dbus-daemon --config-file="$ROOT/tests/e2e/private-bus.conf" --fork --print-address=1 --print-pid=1)
BUS=$(sed -n 1p <<< "$bus_info")
BUS_PID=$(sed -n 2p <<< "$bus_info")
trap 'kill "$BUS_PID" 2> /dev/null || true; kill $(jobs -p) 2> /dev/null || true; wait 2> /dev/null; rm_runtime' EXIT
WAIT_S=5
win() { run "$ANDROMEDA" windows --json | jq -c "[.. | objects | select(.app_id? == \"$APP\")][0] // empty"; }
mapped() { local w; w=$(win); [[ -n $w && $(jq .w <<< "$w") -gt 0 ]]; }
unmapped() { [[ -z $(win) ]]; }
count() { grep -c "$2" "$OUT/viewer-$1.log" || true; }
logged() { (($(count "$1" "$2") >= ${3:-1})); }
start() { # name file
  run env DBUS_SESSION_BUS_ADDRESS="$BUS" ANDROMEDA_PREVIEW_HELPER="$PREVIEW_HELPER" ANDROMEDA_LOG_LEVEL=debug \
    "$VIEWER" "$2" > "$OUT/viewer-$1.log" 2>&1 &
  wait_for "no Viewer window ($1)" mapped
}
action() { # name [parameters]
  DBUS_SESSION_BUS_ADDRESS=$BUS gdbus call --session -d "$APP" -o /dev/andromeda/Viewer \
    -m org.freedesktop.Application.ActivateAction "$1" "${2:-[]}" '{}' > /dev/null
}
pointer() { run "$ROOT/compositor/build-debug/tests/pointer-client" 1280 720 "$@" > /dev/null; }
menu() {
  local w x y
  w=$(win); x=$(jq '.x + (.w * 0.6 | floor)' <<< "$w"); y=$(jq '.y + (.h * 0.4 | floor)' <<< "$w")
  pointer move "$x" "$y" pause 200 press 273 pause 60 release 273; sleep 0.6
  run "$ANDROMEDA" settle > /dev/null # a slow machine has it open later, and its keys go there
}
newest() { [[ $(grep -o "page 1 has [0-9]* marks" "$OUT/viewer-$1.log" | tail -1) == "page 1 has $2 marks" ]]; }

start pdf "$FILE"
wait_for "page 1 was not rendered" logged pdf "shown pdf page 1"
action search "[<'two'>]"
wait_for "the search did not reach page 2" logged pdf "shown hit page 2"
sleep 0.6
# The lines under the heading, which every edition has at the same place.
lines() { run grim -g "460,370 600x240" "$1"; }
# Once two pictures in a row are the same: the way to page 2 takes longer where drawing is slow.
for _ in {1..40}; do
  lines "$OUT/lines-first.png"
  sleep 0.15
  lines "$OUT/lines-again.png"
  cmp -s "$OUT/lines-first.png" "$OUT/lines-again.png" && break
done

# Renamed over the file, as most programs save.
pdf "$NEW/book.pdf" "second edition" 4
mv "$NEW/book.pdf" "$FILE"
wait_for "the renamed PDF was not read again" logged pdf "read again, at page" 1
sleep 0.6
lines "$OUT/lines-second.png"
cmp -s "$OUT/lines-first.png" "$OUT/lines-second.png" || fail "the view left its place in the renamed PDF"
run grim "$OUT/1-read-again.png"
echo "PASS a new version shows where the old one was read"

# Written into the file, as a LaTeX run does.
pdf "$NEW/book.pdf" "third edition" 3
cp "$NEW/book.pdf" "$FILE"
wait_for "the PDF written in place was not read again" logged pdf "read again, at page" 2
echo "PASS a file written in place is read again"

pdf "$NEW/book.pdf" "fourth edition" 3
head -c $(($(stat -c %s "$NEW/book.pdf") / 2)) "$NEW/book.pdf" > "$NEW/half.pdf"
mv "$NEW/half.pdf" "$FILE"
wait_for "half a PDF was not tried" logged pdf "does not open as it is now"
(($(count pdf "read again") == 2)) || fail "half a PDF took the place of the pages"
mv "$NEW/book.pdf" "$FILE"
wait_for "the whole PDF after the half one was not read" logged pdf "read again, at page" 3
echo "PASS half a file leaves the pages"

action app.quit
wait_for "the Viewer did not quit" unmapped

pdf "$NOTES" "my copy" 1
start marks "$NOTES"
wait_for "page 1 was not rendered for the marks" logged marks "shown pdf page 1"
wait_for "the file has marks before any was made" newest marks 0
action edit.select-all
sleep 1 # Highlight is there once the words are known
menu
run wtype -s 200 -k Down -k Down -k Return # Copy, Highlight
wait_for "the page does not list the highlight" newest marks 1
pdf "$NEW/notes.pdf" "another program's edition" 1
mv "$NEW/notes.pdf" "$NOTES"
other=$(sha256sum < "$NOTES")
wait_for "the other version was not asked about" logged marks "changed on disk"
sleep 0.6
(($(count marks "opened pdf") == 1)) || fail "unsaved changes were read over"
[[ $(sha256sum < "$NOTES") == "$other" ]] || fail "the other version was written over"
run wtype -k Escape
sleep 0.6
action edit.undo
wait_for "the highlight was gone after the question" newest marks 0
echo "PASS unsaved changes stay, and the question comes by itself"
action app.quit
wait_for "the Viewer did not quit after the question" unmapped

png "$PICTURE" 200 100
start image "$PICTURE"
wait_for "the picture did not open" logged image "opened image 200x100"
png "$NEW/picture.png" 300 150
mv "$NEW/picture.png" "$PICTURE"
wait_for "the new picture was not shown" logged image "opened image 300x150"
echo "PASS a picture that was written over is shown"
action app.quit
wait_for "the Viewer did not quit after the picture" unmapped

LOCKED=$DOCS/Locked.pdf
locked "$LOCKED" "open sesame" "first edition"
start locked "$LOCKED"
wait_for "the locked PDF did not ask for its password" logged locked "a password is asked for"
run wtype "open sesame"
run wtype -k Return
wait_for "the password did not open it" logged locked "shown pdf page 1"
action search "[<'trail'>]"
wait_for "the search did not find all of them" logged locked "search .* 1 of 15"
run wtype -k F3 -k F3 -k F3 -k F3 -k F3
wait_for "the first match of the second page is not the current one" logged locked "shown hit page 2"
locked "$NEW/locked.pdf" "open sesame" "second edition"
mv "$NEW/locked.pdf" "$LOCKED"
wait_for "the new version was not opened with the password already given" logged locked "read again, at page"
wait_for "the search did not run again with the same match current" logged locked "search .* 6 of 15"
(($(count locked "shown hit page 2") == 1)) || fail "the search moved the view after the file was read again"
echo "PASS a new version of a PDF with a password shows, with its search"

locked "$NEW/locked.pdf" "another word" "third edition"
mv "$NEW/locked.pdf" "$LOCKED"
wait_for "a password that no longer fits did not bring the prompt" logged locked "a password is asked for" 2
run wtype "another word"
run wtype -k Return
wait_for "the new password did not open it" logged locked "opened pdf" 3
wait_for "the search did not run again after the new password" logged locked "search .* 6 of 15" 2
! grep -rqs -e "open sesame" -e "another word" "$OUT/viewer-locked.log" "$RUNTIME/home" || fail "a password is in the log or on the disk"
echo "PASS a password that no longer fits is asked for again, and none is written anywhere"
