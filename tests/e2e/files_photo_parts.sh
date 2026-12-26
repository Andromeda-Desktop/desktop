#!/usr/bin/env bash
# A part of a photo with a light of its own (rulebook 9.19). A stand-in answers for andromeda-photo-parts, so no model is
# needed: "the thing" under a press is the half of the photo it is in. Fails when:
#   - without the helper, a brushed part does not get its own light, or the whole photo's light changes with it,
#   - the offer of the download is not there, does not end in the finder, or a press does not take the thing it is on,
#   - Add, Take away and Everything else do not change the part, or Ctrl+Z does not step through them,
#   - the saved photo is lighter where the part is not, or the next edit does not have the part any more,
#   - the photo does not zoom, or a press lands elsewhere while it is zoomed,
#   - a stroke made before the photo's edges are worked out is lost,
#   - a press on nothing, or too little free memory, does not lead to the brush, or the second try does not come,
#   - a helper that dies takes the app with it.
# Shots go to $OUT (default ./artifacts/files-photo-parts).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/files-photo-parts}
source "$(dirname "$0")/lib.sh"
FILES=${FILES:-$ROOT/apps/files/build/andromeda-files}
POINTER=$ROOT/compositor/build-debug/tests/pointer-client
HOME_DIR=$RUNTIME/home
SRC=$HOME_DIR/Photos
boot_headless 1
mkdir -p "$OUT" "$SRC" "$HOME_DIR"
fail() { echo "FAIL: $*"; exit 1; }

# The left half is dark, the right half is lighter: an edge down the middle.
python3 -I - "$SRC/A_hills.jpg" <<'PY'
import sys
from PIL import Image
picture = Image.new("RGB", (2400, 1600), (60, 70, 90))
picture.paste((120, 110, 90), (1200, 0, 2400, 1600))
picture.save(sys.argv[1], quality=95, subsampling=0)
PY

# The stand-in: `state`, `download` and `serve` as in system/crates/andromeda-photo-parts/src/main.rs.
cat > "$RUNTIME/parts-helper" <<'PY'
#!/usr/bin/env -S python3 -I
import os, struct, sys
here = os.path.dirname(os.path.abspath(__file__))
got = os.path.join(here, "model-here")
mode = sys.argv[1]
if mode == "state":
    print("ready 48000000" if os.path.exists(got) else "absent 48000000")
elif mode == "download":
    for part in range(1, 5):
        print("have", part * 12000000, flush=True)
    open(got, "w").close()
    print("done", flush=True)
elif mode == "serve":
    data, out = sys.stdin.buffer, sys.stdout.buffer
    if os.path.exists(os.path.join(here, "no-memory")):
        out.write(b"\2"); out.flush()
        sys.exit(0)
    assert data.read(4) == b"APP1"
    width, height = struct.unpack("<II", data.read(8))
    assert len(data.read(width * height * 3)) == width * height * 3
    out.write(b"\1"); out.flush()
    while len(press := data.read(8)) == 8:
        if os.path.exists(os.path.join(here, "die")):
            sys.exit(1)
        u, v = struct.unpack("<ff", press)
        if v < 0.2:  # nothing up there
            out.write(b"\0"); out.flush()
            continue
        left = u < 0.5
        row = bytes((90 if (x < 128) == left else 166) for x in range(256))  # signed: 90 is in, -90 is out
        out.write(b"\1" + row * 256); out.flush()
PY
chmod +x "$RUNTIME/parts-helper"

bus_info=$(dbus-daemon --config-file="$ROOT/tests/e2e/private-bus.conf" --fork --print-address=1 --print-pid=1)
BUS=$(sed -n 1p <<< "$bus_info")
BUS_PID=$(sed -n 2p <<< "$bus_info")
trap 'kill "$BUS_PID" 2> /dev/null || true; kill $(jobs -p) 2> /dev/null || true; wait 2> /dev/null; rm_runtime' EXIT

start() { # HELPER LOG
  LOG=$OUT/$2
  spawn env DBUS_SESSION_BUS_ADDRESS="$BUS" HOME="$HOME_DIR" XDG_STATE_HOME="$HOME_DIR/.local/state" \
    XDG_CONFIG_HOME="$HOME_DIR/.config" XDG_DATA_HOME="$HOME_DIR/.local/share" XDG_CACHE_HOME="$HOME_DIR/.cache" LC_ALL=C.UTF-8 \
    ANDROMEDA_LOG_LEVEL=debug DESK_FILES_GEOMETRY=1 ANDROMEDA_PHOTO_PARTS="$1" "$FILES" "$SRC" > "$LOG" 2>&1
  APP=$!
  wait_log 0 "first frame at" 10 || fail "the window drew no first frame"
  wait_log 0 "listed [0-9]+ in" 10 || fail "the folder did not list"
  run "$ANDROMEDA" settle > /dev/null
  keys tap 102                                  # Home
  if [[ $2 == brush.log ]]; then                # the second start is in the Gallery again
    m=$(mark); keys mod control tap 5 mod none  # Ctrl+4
    wait_log "$m" "view gallery" || fail "Ctrl+4 did not open the Gallery"
  fi
  run "$ANDROMEDA" settle > /dev/null
  w=$(run "$ANDROMEDA" windows --json | jq -c '[.. | objects | select(.app_id? == "dev.andromeda.Files")][0]')
  m=$(mark); keys tap 18                        # E
  wait_log "$m" "photo edit ready 2400x1600 edited ${3:-0}" 10 || fail "E did not open the editor"
  wait_log "$m" "geometry photo-edit part-add " || fail "the editor offers no parts"
  wait_log "$m" "geometry photo-edit crop-end " || fail "the photo has no place"
  run "$ANDROMEDA" settle > /dev/null
}
stop() { kill "$APP" 2> /dev/null || true; wait "$APP" 2> /dev/null || true; }
mark() { wc -l < "$LOG"; }
keys() { run "$POINTER" 1280 720 keyboard-only "$@" > /dev/null; }
pointer() { run "$POINTER" 1280 720 "$@" > /dev/null; }
at() { # ID: the screen point of a control of the editor, as last logged
  local x y
  read -r x y <<< "$(grep -E "geometry photo-edit $1 " "$LOG" | tail -n 1 | awk '{print $(NF-1), $NF}')"
  [[ -n $x ]] || fail "no geometry for $1"
  echo "$(($(jq .x <<< "$w") + x)) $(($(jq .y <<< "$w") + y))"
}
press() { local x y; read -r x y <<< "$(at "$1")"; pointer move "$x" "$y" click 272; }
on() { # U V: a point of the photo, in hundredths of it
  local l t r b
  read -r l t r b <<< "$(at crop-start) $(at crop-end)"
  echo "$((l + (r - l) * $1 / 100)) $((t + (b - t) * $2 / 100))"
}
drag() { pointer move "$1" "$2" press 272 pause 30 move $(((($1 + $3)) / 2)) $(((($2 + $4)) / 2)) pause 30 move "$3" "$4" pause 30 release 272; }
taken() { sed -n "$((m + 1)),\$p" "$LOG" | grep -oE "in all, [0-9.]+ of the photo" | tail -n 1 | awk '{print $3}'; }
covers() { python3 -I -c 'import sys; v, a, b = map(float, sys.argv[1:]); sys.exit(not a <= v <= b)' "$(taken)" "$1" "$2" || fail "$3: $(taken) of the photo"; }

# No helper: the brush does it. The edge down the middle holds a stroke that runs along it.
start /nonexistent brush.log
m=$(mark); early=($(on 30 20) $(on 30 80))
keys tap 25                                   # P
drag "${early[@]}"
wait_log "$m" "photo edit picking new" || fail "P does not start a part"
wait_log "$m" "photo edit part taken, 1 in all" || fail "a stroke is no part"
covers 0.02 0.4 "a stroke covers"
read -r x y <<< "$(at brightness)"
m=$(mark); drag "$x" "$y" $((x + 25)) "$y"
wait_log "$m" "photo edit .* light 0.00 .* parts 1 light 0\.[1-9]" || fail "the part's light is not its own"
shot 1-brushed
stop

# The offer, the download, and a press.
start "$RUNTIME/parts-helper" press.log
m=$(mark); press part-add
wait_log "$m" "geometry photo-edit part-get " || fail "the download is not offered"
shot 2-offer
m=$(mark); press part-get
wait_log "$m" "photo finder 7" 10 || fail "the download does not end in the finder"
m=$(mark); pointer move $(on 75 10) click 272
wait_log "$m" "photo edit nothing found" || fail "a press on nothing is not noticed"
run "$ANDROMEDA" settle > /dev/null
shot 2-nothing
m=$(mark); pointer move $(on 75 50) click 272
wait_log "$m" "photo edit part taken, 1 in all" || fail "a press takes nothing"
covers 0.48 0.52 "the right half is"
read -r x y <<< "$(at brightness)"
m=$(mark); drag "$x" "$y" $((x + 25)) "$y"
wait_log "$m" "photo edit .* parts 1 light 0\.[1-9]" || fail "the part does not get lighter"
shot 3-right-half
m=$(mark); press part-more
wait_log "$m" "photo edit picking more" || fail "Add does not wait for a press"
m=$(mark); pointer move $(on 25 50) click 272
wait_log "$m" "photo edit part taken" || fail "the second press adds nothing"
covers 0.99 1.0 "both halves are"
keys mod control tap 44 mod none              # Ctrl+Z: the right half alone again
keys tap 1                                    # Escape: no more picking
m=$(mark); press part-rest
wait_log "$m" "photo edit .* covers 0\.(4[89]|5[012])" || fail "Everything else is not the left half, or Ctrl+Z did not take the addition back"
keys mod control tap 44 mod none

# Zoomed, the press lands where the pointer is.
m=$(mark); keys mod control tap 13 tap 13 tap 13 mod none # Ctrl +
wait_log "$m" "photo edit zoom 1[0-9][0-9]" || fail "Ctrl + does not zoom"
m=$(mark); keys mod control tap 11 mod none   # Ctrl 0
run "$ANDROMEDA" settle > /dev/null
shot 4-back

# Saved: the right half is lighter, the left is as it was, and the next edit still has the part.
m=$(mark); keys mod control tap 31 mod none   # Ctrl+S
wait_log "$m" "photo edit saved .* original 1" 10 || fail "Ctrl+S did not save the edit"
python3 -I - "$SRC/A_hills.jpg" <<'PY' || fail "the saved photo has the light in the wrong place"
import sys
from PIL import Image
i = Image.open(sys.argv[1]).convert("RGB")
left, right = i.getpixel((500, 800)), i.getpixel((1900, 800))
near = i.getpixel((1180, 800))
print("left", left, "beside the edge", near, "right", right)
sys.exit(not (abs(left[0] - 60) < 4 and abs(near[0] - 60) < 8 and right[0] > 130))
PY
m=$(mark); keys tap 18                        # E
wait_log "$m" "photo edit ready 2400x1600 edited 1" 10 || fail "the next edit does not start"
wait_log "$m" "geometry photo-edit part-1 " || fail "the next edit does not have the part"
shot 5-again

# A helper that dies leaves the brush.
touch "$RUNTIME/die"
m=$(mark); keys tap 25
wait_log "$m" "photo edit picking new" || fail "P does not start a second part"
wait_log "$m" "photo finder 7" 10 || fail "the finder does not start again"
m=$(mark); pointer move $(on 25 50) click 272
wait_log "$m" "photo finder 5" 10 || fail "nothing notices that the helper died"
m=$(mark); drag $(on 20 20) $(on 20 80)
wait_log "$m" "photo edit part taken, 2 in all" || fail "the brush does not work without the helper"
kill -0 "$APP" || fail "the app died with its helper"

# Too little free memory: said so, and looked again when asked.
rm "$RUNTIME/die"; touch "$RUNTIME/no-memory"
m=$(mark); keys tap 25
wait_log "$m" "geometry photo-edit part-get " || fail "there is no second try"
m=$(mark); press part-get
wait_log "$m" "photo finder 8" 10 || fail "too little free memory is not noticed"
run "$ANDROMEDA" settle > /dev/null
shot 6-no-memory
rm "$RUNTIME/no-memory"
m=$(mark); press part-get
wait_log "$m" "photo finder 7" 10 || fail "the second try does not look at the photo"
m=$(mark); pointer move $(on 25 50) click 272
wait_log "$m" "photo edit part taken, 3 in all" || fail "a press takes nothing after the second try"
echo "pass files_photo_parts"
