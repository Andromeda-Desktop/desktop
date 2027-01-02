#!/usr/bin/env bash
# Viewer: nothing flashes, goes blank or jumps on the way. What the display shows is recorded and looked at frame by frame,
# and the record is held against the display's own list of the frames it showed. Fails when:
#   - a frame of that list is not in the record: what was not seen is not said to be clean,
#   - the sheet Share opens stands there and then pushes its Save button down, or the button is gone or jumps while
#     another kind of copy is picked,
#   - Home and End reach distinct page bodies without losing the words on the way,
#   - the words on the screen go for a frame: while a page is turned, the pages are shown side by side, the view goes to
#     full screen, the file is written anew on the disk, the text view opens, or it is zoomed and turned fast,
#   - going to full screen and back leaves the view at another place,
#   - a page that is one large photo is empty in the text view, or when the view comes back to it, while it is drawn,
#   - a highlight on an enlarged page goes again before it stays,
#   - the letters stay soft after one step of the wheel made the page a little larger.
# Writes viewer.log and, for what failed, the frames as pictures NAME-*.png to $OUT (default ./artifacts/viewer-smooth).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/viewer-smooth}
source "$(dirname "$0")/lib.sh"
APP=dev.andromeda.Viewer
CAPTURE=$ROOT/compositor/build-debug/tests/capture-client
boot_headless 1

FAILED=0
fail() { echo "FAIL: $*"; exit 1; }
FILE=$RUNTIME/home/Book.pdf
LOOK=$RUNTIME/look.py
mkdir -p "$RUNTIME/home"

python3 -I - "$FILE" <<'PY'
# 24 pages of lines, and on the first one a picture that a copy can make smaller.
import random, sys
random.seed(1)
words = "the trail leaves road at stone arch and drops to river where farmers mend walls in spring while children count boats".split()
pages = 24
objects = [b"<< /Type /Catalog /Pages 2 0 R >>",
           f"<< /Type /Pages /Count {pages} /Kids [{' '.join(f'{5 + 2 * i} 0 R' for i in range(pages))}] >>".encode(),
           b"<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>"]
side = 900
noise = bytes(min(255, 60 + (x * 120) // side + random.randrange(50)) for _ in range(side) for x in range(side))
objects.append(f"<< /Type /XObject /Subtype /Image /Width {side} /Height {side} /ColorSpace /DeviceGray /BitsPerComponent 8 /Length {len(noise)} >>\nstream\n".encode() + noise + b"\nendstream")
for i in range(pages):
    text = []
    # The first and last pages carry different strips through their bodies, never just in a heading or sidebar.
    if i in (0, pages - 1):
        color = "0.85 0.10 0.65" if i == 0 else "0.10 0.75 0.25"
        text.append(f"q {color} rg 300 20 28 752 re f Q")
    text.append(f"BT /F 24 Tf 72 712 Td (Page {i + 1}) Tj ET")
    for line in range(38 if i else 12):
        text.append(f"BT /F 11 Tf 72 {680 - 16 * line} Td ({' '.join(random.choice(words) for _ in range(13))}) Tj ET")
    if i == 0:
        text.append("q 300 0 0 300 156 160 cm /P Do Q")
    body = "\n".join(text).encode()
    objects.append(f"<< /Type /Page /Parent 2 0 R /MediaBox [0 0 612 792] /Contents {6 + 2 * i} 0 R /Resources << /Font << /F 3 0 R >> /XObject << /P 4 0 R >> >> >>".encode())
    objects.append(f"<< /Length {len(body)} >>\nstream\n".encode() + body + b"\nendstream")
objects.append(b"<< /Author (Asha Rai) >>")
out, at = bytearray(b"%PDF-1.6\n"), []
for i, body in enumerate(objects):
    at.append(len(out))
    out += f"{i + 1} 0 obj\n".encode() + body + b"\nendobj\n"
table = len(out)
out += f"xref\n0 {len(at) + 1}\n0000000000 65535 f \n".encode() + b"".join(b"%010d 00000 n \n" % a for a in at)
out += f"trailer\n<< /Size {len(at) + 1} /Root 1 0 R /Info {len(objects)} 0 R >>\nstartxref\n{table}\n%%EOF\n".encode()
open(sys.argv[1], "wb").write(out)
PY

cat > "$LOOK" <<'PY'
# look.py HOW NAME RECORD OUT X Y W H SHOWN: what the frames of one action show in the window; exit 1 when it is a fault.
# SHOWN lists when the display showed each frame since the action began, in ns, as the record names them.
import sys
from PIL import Image, ImageChops, ImageDraw

def fault(why, at):
    for i in range(max(0, at - 1), min(len(frames), at + 2)):
        frames[i].save(f"{out}/{name}-{i}.png")
    print(f"FAIL: {name}: {why}, {times[at] - times[0]} ms after the start, frame {at} of {len(frames)}")
    sys.exit(1)

def inked(frame):  # blocks with letters or a picture in them, sharp or soft
    grey = frame.convert("L")
    edges = ImageChops.difference(grey, ImageChops.offset(grey, 3, 0)).reduce(16)
    return sum(1 for v in edges.tobytes() if v >= 2)

def page_body(frame):
    # The middle of the document view excludes the sidebar's thumbnails and the window's controls.
    w, h = frame.size
    return frame.crop((3 * w // 10, h // 6, 9 * w // 10, 9 * h // 10))

def markers(body):
    first = last = 0
    px = body.reduce(2).tobytes()
    for r, g, b in zip(px[0::3], px[1::3], px[2::3]):
        first += r > 130 and b > 100 and r - g > 70 and b - g > 55
        last += g > 130 and g - r > 70 and g - b > 60
    # A full-size strip, unlike a stray coloured pixel.
    return first >= 64, last >= 64

def body_ink(body):
    # Remove the coloured marker itself: a strip on otherwise blank paper is not the expected text.
    r, g, b = body.split()
    high = ImageChops.lighter(ImageChops.lighter(r, g), b)
    low = ImageChops.darker(ImageChops.darker(r, g), b)
    coloured = ImageChops.subtract(high, low).point(lambda n: 255 if n > 50 else 0)
    grey = body.convert("L")
    grey.paste(255, mask=coloured)
    return inked(grey)

def jump_problem(frames, end):
    # A frame count proves neither motion nor a destination.
    if len(frames) < 3:
        return "fewer than three frames", 0
    bodies = [page_body(f) for f in frames]
    initial, final = (True, False), (False, True)
    if not end:
        initial, final = final, initial
    start_marks, end_marks = markers(bodies[0]), markers(bodies[-1])
    if start_marks != initial:
        return f"wrong source page marker: {start_marks}", 0
    if end_marks != final:
        return f"wrong destination page marker: {end_marks}", len(frames) - 1
    ink = [body_ink(body) for body in bodies]
    for i, value in ((0, ink[0]), (len(frames) - 1, ink[-1])):
        if value < 12:
            return "no page-body text at an endpoint", i
    least = 0.6 * min(ink[0], ink[-1])
    for i, value in enumerate(ink):
        if value < least:
            return f"page-body text disappears ({value} blocks, {ink[0]} before and {ink[-1]} after)", i
    return None

def test_jump_oracle():
    def page(colour=None, text=True, sidebar=False):
        frame = Image.new("RGB", (1000, 700), "white")
        draw = ImageDraw.Draw(frame)
        if colour is not None:
            x = 100 if sidebar else 520
            draw.rectangle((x, 140, x + 27, 630), fill=colour)
        if text:
            for y in range(160, 620, 24):
                for x in range(340, 870, 20):
                    draw.rectangle((x, y, x + 10, y + 5), fill="black")
        return frame

    pink, green = (217, 26, 166), (26, 191, 64)
    first, middle, last = page(pink), page(), page(green)
    blank = page(text=False)
    cases = [
        ("end", [first, middle, last], True, True),
        ("home", [last, middle, first], False, True),
        ("no motion", [first, first, first], True, False),
        ("all white", [blank, blank, blank], True, False),
        ("blank in transit", [first, blank, last], True, False),
        ("wrong direction", [last, middle, first], True, False),
        ("markers without text", [page(pink, False), middle, page(green, False)], True, False),
        ("thumbnail only", [first, middle, page(green, sidebar=True)], True, False),
    ]
    for name, frames, end, expected in cases:
        problem = jump_problem(frames, end)
        if (problem is None) != expected:
            raise SystemExit(f"jump oracle control {name}: expected {expected}, got {problem}")
        print(f"PASS jump oracle control: {name}")

def button(frame):  # where the wide button in the accent colour stands: its middle row
    small = frame.reduce(4)
    sw, sh = small.size
    px = small.load()
    rows = []
    for row in range(sh):
        run = best = 0
        for col in range(sw):
            r, g, b = px[col, row]
            run = run + 1 if b > 130 and b - g > 45 and b - r > 35 else 0
            best = max(best, run)
        if best * 4 > 250:
            rows.append(row)
    return 4 * sum(rows) / len(rows) if rows else None

def yellow(frame):
    px = frame.reduce(4).tobytes()
    return sum(1 for r, g, b in zip(px[0::3], px[1::3], px[2::3]) if r - b > 50 and g - b > 35)

if sys.argv[1:] == ["self-test"]:
    test_jump_oracle()
    sys.exit(0)

how, name, record, out = sys.argv[1:5]
x, y, w, h = map(int, sys.argv[5:9])
frames, times, seen = [], [], set()
with open(record, "rb") as raw:
    for line in open(record + ".idx"):
        fw, fh, ms, form, ns = map(int, line.split())
        data = raw.read(fw * fh * 4)
        if len(data) < fw * fh * 4:
            break
        red_first = form in (0x34324258, 0x34324241)  # XBGR8888, ABGR8888
        frames.append(Image.frombytes("RGB", (fw, fh), data, "raw", "RGBX" if red_first else "BGRX").crop((x, y, x + w, y + h)))
        times.append(ms)
        seen.add(ns)
with open(sys.argv[9]) as lines:
    shown = [int(line) for line in lines]
missed = [t for t in shown if t not in seen]
print(f"{name}: {len(shown) - len(missed)} of the {len(shown)} frames the display showed are in the record")
if missed:
    start = times[0] if times else missed[0] // 1000000
    print(f"FAIL: {name}: not recorded:", ", ".join(f"{t // 1000000 - start} ms" for t in missed))
    sys.exit(1)

if len(frames) < 3:
    print(f"FAIL: {name}: only {len(frames)} captured frames")
    sys.exit(1)
print(f"{name}: {len(frames)} frames in {times[-1] - times[0]} ms")
if how in ("jump-end", "jump-home"):
    if not shown:
        print(f"FAIL: {name}: no output presentations recorded for the jump")
        sys.exit(1)
    if problem := jump_problem(frames, how == "jump-end"):
        fault(*problem)
elif how == "blank":
    ink = [inked(f) for f in frames]
    print("  ink", *ink)
    least = 0.6 * min(ink[0], ink[-1])
    for i, now in enumerate(ink):
        if now < least:
            fault(f"the words are gone ({now} blocks, {ink[0]} before and {ink[-1]} after)", i)
elif how in ("opens", "changes"):
    at = [button(f) for f in frames]
    print("  button", *("-" if a is None else round(a) for a in at))
    if at[-1] is None:
        fault("there is no button", len(at) - 1)
    first = next(i for i, a in enumerate(at) if a is not None)
    if how == "opens":
        for i in range(first, len(at)):
            if at[i] is None or abs(at[i] - at[-1]) > 60:  # as it grows from its corner it comes some way
                fault("the button moved after it was there", i)
    else:
        way = 1 if at[-1] > at[0] else -1
        for i in range(1, len(at)):
            if at[i] is None:
                fault("the button is gone", i)
            if (at[i] - at[i - 1]) * way < -6 or (at[i] - at[-1]) * way > 12:
                fault("the button goes back and forth", i)
        if sum(1 for a in at if abs(a - at[0]) > 8 and abs(a - at[-1]) > 8) == 0 and abs(at[0] - at[-1]) > 40:
            fault("the button jumped", len(at) - 1)
elif how == "photo":  # the middle of the window is never empty paper
    middle = (w // 3, h // 4, 5 * w // 6, 3 * h // 4)
    empty = [sum(f.crop(middle).convert("L").reduce(4).histogram()[244:]) for f in frames]
    of = frames[0].crop(middle).reduce(4)
    empty = [100 * n // (of.width * of.height) for n in empty]
    print("  empty", *empty)
    for i, now in enumerate(empty):
        if now > 97:
            fault("the page is empty", i)
elif how == "mark":
    some = [yellow(f) for f in frames]
    print("  yellow", *some)
    if some[-1] < 30:
        fault("nothing is highlighted", len(some) - 1)
    most = 0
    for i, now in enumerate(some):
        most = max(most, now)
        if most > 0.7 * some[-1] and now < 0.7 * some[-1]:
            fault("the highlight goes again", i)
PY
python3 -I "$LOOK" self-test

bus_info=$(dbus-daemon --config-file="$ROOT/tests/e2e/private-bus.conf" --fork --print-address=1 --print-pid=1)
BUS=$(sed -n 1p <<< "$bus_info")
BUS_PID=$(sed -n 2p <<< "$bus_info")
trap 'kill "$BUS_PID" 2> /dev/null || true; kill $(jobs -p) 2> /dev/null || true; wait 2> /dev/null; rm_runtime' EXIT
WAIT_S=10
logged() { grep -q "$1" "$OUT/viewer.log"; }
action() {
  DBUS_SESSION_BUS_ADDRESS=$BUS gdbus call --session -d "$APP" -o /dev/andromeda/Viewer -m org.freedesktop.Application.ActivateAction "$1" "[]" '{}' > /dev/null
}
keys() { run wtype "$@"; }
pointer() { run "$ROOT/compositor/build-debug/tests/pointer-client" 1280 800 "$@" > /dev/null; }
press() { pointer move "$((X + $1))" "$((Y + $2))" pause 60 click 272; }
# film NAME HOW SECONDS COMMAND...: records the display while the command runs and for as long after it, then looks.
film() {
  local name=$1 how=$2 seconds=$3 record=$RUNTIME/record
  shift 3
  run "$ANDROMEDA" settle > /dev/null
  rm -f "$record" "$record.idx"
  run "$CAPTURE" --record "$record" > "$RUNTIME/capture.log" 2>&1 &
  local pid=$!
  poll_for 5 test -s "$record.idx" || fail "the display is not recorded: $(tail -n 2 "$RUNTIME/capture.log")"
  sleep 0.1
  run "$ANDROMEDA" output-frames --json > /dev/null # the list begins
  "$@"
  sleep "$seconds"
  run "$ANDROMEDA" settle > /dev/null
  run "$ANDROMEDA" output-frames --json | jq -r '.[][]' > "$RUNTIME/shown"
  sleep 0.1
  pkill -P "$pid" 2> /dev/null || true # it writes what it has, then ends
  wait "$pid" 2> /dev/null || true
  python3 -I "$LOOK" "$how" "$name" "$record" "$OUT" "$X" "$Y" "$W" "$H" "$RUNTIME/shown" > "$RUNTIME/looked" || { FAILED=1; grep "^FAIL" "$RUNTIME/looked" >> "$RUNTIME/faults" || true; }
  cat "$RUNTIME/looked"
  rm -f "$record"
}

spawn env DBUS_SESSION_BUS_ADDRESS="$BUS" ANDROMEDA_PREVIEW_HELPER="$PREVIEW_HELPER" ANDROMEDA_LOG_LEVEL=debug \
  "$VIEWER" "$FILE" > "$OUT/viewer.log" 2>&1
wait_for "page 1 was not rendered" logged "shown pdf page 1"
sleep 1
run "$ANDROMEDA" settle > /dev/null
read -r X Y W H < <(run "$ANDROMEDA" windows --json | jq -r "[.. | objects | select(.app_id? == \"$APP\")][0] | \"\(.x) \(.y) \(.w) \(.h)\"")
run grim "$OUT/1-window.png"

# Share. What the sheet is drawn with is made the first time, which takes a machine without a graphics card long.
action file.share
sleep 3
keys -k Escape
sleep 1
film share opens 1.5 action file.share
run grim "$OUT/2-share.png"
film word changes 1 press 734 148
film pdf changes 1 press 642 148
keys -k Escape
sleep 0.6

film end jump-end 1 keys -k End
film home jump-home 1 keys -k Home
keys -k Next -k Next -k Next
sleep 1
film turn blank 0.8 action view.turn-right
film turn-back blank 0.8 action view.turn-left
fast() {
  for _ in {1..4}; do action view.zoom-in; sleep 0.05; action view.turn-right; sleep 0.05; action view.zoom-out; sleep 0.05; done
}
film fast blank 1.2 fast
film pages blank 1 action tool.pages
film read blank 1 action tool.read
keys -k Next -k Next -k Next -k Next -k Next -k Next
sleep 1.2
run "$ANDROMEDA" settle > /dev/null
run grim -g "$((X + 300)),$((Y + 100)) 700x550" "$OUT/3-place.png"
film full blank 1 keys -k F11
film window blank 1 keys -k F11
run grim -g "$((X + 300)),$((Y + 100)) 700x550" "$OUT/3-place-again.png"
python3 -I - "$OUT/3-place.png" "$OUT/3-place-again.png" <<'PY' || { echo "FAIL: full screen and back left the view at another place"; FAILED=1; }
import sys
from PIL import Image
# A place a few px off is the same one: the pages are fitted twice.
a, b = (Image.open(p).convert("L") for p in sys.argv[1:3])
def rows(image):
    return image.resize((1, image.height), Image.BOX).tobytes()
a, b = rows(a), rows(b)
def off(by):
    both = [(a[i], b[i + by]) for i in range(len(a)) if 0 <= i + by < len(b)]
    return sum(abs(p - q) for p, q in both) / len(both)
best = min(range(-12, 13), key=off)
print("place off by", best, "px, differs by", round(off(best), 2))
sys.exit(off(best) > 3)
PY
cp "$FILE" "$RUNTIME/home/new.pdf"
film disk blank 2 mv "$RUNTIME/home/new.pdf" "$FILE"
wait_for "the file was not read again" logged "read again"
film text blank 1.2 action view.text
film text-back blank 1 action view.text

# A little larger: as sharp as it was once the wheel rests.
sharp() {
  run grim -g "$((X + 300)),$((Y + 100)) 700x550" "$RUNTIME/sharp.png"
  python3 -I - "$RUNTIME/sharp.png" <<'PY'
import sys
from PIL import Image, ImageChops
grey = Image.open(sys.argv[1]).convert("L")
steps = ImageChops.difference(grey, ImageChops.offset(grey, 1, 0)).histogram()
print(1000 * sum(steps[150:]) // max(1, sum(steps[30:])))
PY
}
before=$(sharp)
pointer move "$((X + 600))" "$((Y + 300))" mod control notch -1 pause 60 mod none
sleep 1.2
after=$(sharp)
echo "hard edges per thousand: $before, and $after one step larger"
(( after * 10 >= before * 7 )) || { echo "FAIL: the letters stay soft after a step of the wheel"; FAILED=1; }
action view.zoom-fit
sleep 0.6

# On a page that is drawn in parts.
for _ in 1 2 3 4 5 6; do action view.zoom-in; sleep 0.3; done
sleep 1
run grim "$OUT/4-large.png"
action tool.mark
sleep 0.5
film highlight mark 1.5 pointer move "$((X + 420))" "$((Y + 330))" press 272 pause 50 move "$((X + 600))" "$((Y + 330))" pause 30 move "$((X + 900))" "$((Y + 330))" pause 30 release 272

# The check itself: a recorder that stands still for a moment is found out.
stalled() {
  pkill -STOP -f -- "--record $RUNTIME/record"
  action tool.read; sleep 0.25
  pkill -CONT -f -- "--record $RUNTIME/record"
}
SO_FAR=$FAILED
touch "$RUNTIME/faults"
cp "$RUNTIME/faults" "$RUNTIME/faults-so-far"
film stalled blank 0.5 stalled > "$OUT/stalled.txt"
sed -n "s/^FAIL: stalled: /stalled, as it has to be: /p" "$OUT/stalled.txt" | cut -c1-120
grep -q "^FAIL: stalled: not recorded" "$OUT/stalled.txt" || { echo "FAIL: frames that were not recorded went unnoticed"; SO_FAR=1; }
FAILED=$SO_FAR
mv "$RUNTIME/faults-so-far" "$RUNTIME/faults"

# A page that is one large photo takes long to draw. The text view shows it from the start, and so does the way back to it.
python3 -I - "$RUNTIME/home/Photo.pdf" <<'PY'
import io, sys
from PIL import Image, ImageDraw
side = (3825, 4950)
photo = Image.effect_noise(side, 40)
draw = ImageDraw.Draw(photo)
for i in range(0, 4950, 300):
    for j in range(0, 3825, 300):
        draw.ellipse((j + 40, i + 40, j + 240, i + 240), fill=(i + j) * 255 // 8800)
data = io.BytesIO()
Image.merge("CMYK", (photo, photo.transpose(Image.Transpose.ROTATE_180), photo, Image.new("L", side, 20))).save(data, "JPEG", quality=92)
pages = 20
objects = [b"<< /Type /Catalog /Pages 2 0 R >>",
           f"<< /Type /Pages /Count {pages} /Kids [{' '.join(f'{5 + 2 * i} 0 R' for i in range(pages))}] >>".encode(),
           b"<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>",
           f"<< /Type /XObject /Subtype /Image /Width {side[0]} /Height {side[1]} /ColorSpace /DeviceCMYK /BitsPerComponent 8 /Filter /DCTDecode /Length {len(data.getvalue())} >>\nstream\n".encode()
           + data.getvalue() + b"\nendstream"]
for i in range(pages):
    lines = "\n".join(f"BT /F 11 Tf 72 {712 - 16 * line} Td (Line {line} of page {i + 1} tells where the trail leaves the road and drops to the river) Tj ET" for line in range(40))
    body = (lines if i else "q 612 0 0 792 0 0 cm /P Do Q").encode()
    objects.append(f"<< /Type /Page /Parent 2 0 R /MediaBox [0 0 612 792] /Contents {6 + 2 * i} 0 R /Resources << /Font << /F 3 0 R >> /XObject << /P 4 0 R >> >> >>".encode())
    objects.append(f"<< /Length {len(body)} >>\nstream\n".encode() + body + b"\nendstream")
out, at = bytearray(b"%PDF-1.6\n"), []
for i, body in enumerate(objects):
    at.append(len(out))
    out += f"{i + 1} 0 obj\n".encode() + body + b"\nendobj\n"
table = len(out)
out += f"xref\n0 {len(at) + 1}\n0000000000 65535 f \n".encode() + b"".join(b"%010d 00000 n \n" % a for a in at)
out += f"trailer\n<< /Size {len(at) + 1} /Root 1 0 R >>\nstartxref\n{table}\n%%EOF\n".encode()
open(sys.argv[1], "wb").write(out)
PY
pkill -f -- "$FILE" || true # the Viewer with the book
wait_gone() { ! pgrep -f -- "$FILE" > /dev/null; }
poll_for 10 wait_gone || fail "the first Viewer is still there"
spawn env DBUS_SESSION_BUS_ADDRESS="$BUS" ANDROMEDA_PREVIEW_HELPER="$PREVIEW_HELPER" ANDROMEDA_LOG_LEVEL=debug \
  "$VIEWER" "$RUNTIME/home/Photo.pdf" > "$OUT/viewer-photo.log" 2>&1
photo_shown() { grep -q "shown pdf page 1" "$OUT/viewer-photo.log"; }
wait_for "the photo was not drawn" photo_shown
sleep 2
read -r X Y W H < <(run "$ANDROMEDA" windows --json | jq -r "[.. | objects | select(.app_id? == \"$APP\")][0] | \"\(.x) \(.y) \(.w) \(.h)\"")
run grim "$OUT/5-photo.png"
film photo-text photo 2 action view.text
run grim "$OUT/6-photo-text.png"
film photo-pages photo 2 action view.text
film photo-end blank 1 keys -k End
film photo-home photo 2 keys -k Home
run grim "$OUT/7-photo-again.png"

# Said once more at the end: the run on GitHub shows the last lines alone.
[[ $FAILED == 0 ]] || { cat "$RUNTIME/faults"; exit 1; }
echo "PASS"
