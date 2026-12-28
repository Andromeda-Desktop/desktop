#!/usr/bin/env bash
# The header of every app that uses the shared one, in a wide and a narrow window, Files also with an open search and
# with more tabs. Shots only, the top of each window: $OUT/<app>-<width>.png.
set -uo pipefail
OUT=${OUT:-$(pwd)/artifacts/app-headers}
E2E_DIR=$(cd "$(dirname "$0")" && pwd)
source "$E2E_DIR/lib.sh"
set +e
H=$RUNTIME/home
STUB=$RUNTIME/store
mkdir -p "$OUT" "$STUB/applications" "$RUNTIME/dbus-services" "$H/.config" "$H/Pictures/Trip" "$H/Music/Album" "$H/Documents" "$H/Downloads"
printf 'XDG_PICTURES_DIR="$HOME/Pictures"\nXDG_MUSIC_DIR="$HOME/Music"\n' > "$H/.config/user-dirs.dirs"
sed "s|</busconfig>|<servicedir>$RUNTIME/dbus-services</servicedir></busconfig>|" "$E2E_DIR/private-bus.conf" > "$RUNTIME/activation-bus.conf"
printf '[D-BUS Service]\nName=org.andromeda.Store1\nExec=/usr/bin/python3 -I "%s" "%s"\n' "$E2E_DIR/store_stub.py" "$STUB" \
  > "$RUNTIME/dbus-services/org.andromeda.Store1.service"
PRIVATE_BUS_CONFIG=$RUNTIME/activation-bus.conf boot_headless 1
printf '\n[output.HEADLESS-1]\nmode = "2880x1800@60"\nscale = 2\n' >> "$RUNTIME/andromeda.toml"
run "$ANDROMEDA" msg config-reload > /dev/null
scale_is_2() { run "$ANDROMEDA" outputs --json | jq -e '.[0].scale == 2' > /dev/null; }
poll_for 5 scale_is_2

for i in 1 2 3 4 5 6; do
  ffmpeg -y -loglevel error -f lavfi -i "testsrc2=size=960x640" -vf "hue=h=$((i * 60))" -frames:v 1 "$H/Pictures/Trip/photo-$i.jpg"
done
for n in 1 2; do
  ffmpeg -y -loglevel error -f lavfi -i "sine=frequency=440:duration=5" -c:a flac -metadata title="Track $n" -metadata artist=Andromeda \
    -metadata album="Album" "$H/Music/Album/0$n.flac"
done
printf 'A first line\n\n# A heading\n\nSome words.\n' > "$H/Documents/notes.md"
python3 -I - "$H/Documents/Report.pdf" <<'PY'
import sys
objects = [b"<< /Type /Catalog /Pages 2 0 R >>", b"<< /Type /Pages /Count 2 /Kids [3 0 R 4 0 R] >>"] + \
    [b"<< /Type /Page /Parent 2 0 R /MediaBox [0 0 612 792] /Contents 5 0 R /Resources << /Font << /F 6 0 R >> >> >>"] * 2 + \
    [b"<< /Length 44 >>\nstream\nBT /F 24 Tf 72 700 Td (Quarterly plan) Tj ET \nendstream", b"<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>"]
out, at = bytearray(b"%PDF-1.6\n"), []
for i, body in enumerate(objects):
    at.append(len(out)); out += b"%d 0 obj\n" % (i + 1) + body + b"\nendobj\n"
table = len(out)
out += b"xref\n0 %d\n0000000000 65535 f \n" % (len(at) + 1) + b"".join(b"%010d 00000 n \n" % a for a in at)
out += b"trailer\n<< /Size %d /Root 1 0 R >>\nstartxref\n%d\n%%%%EOF\n" % (len(at) + 1, table)
open(sys.argv[1], "wb").write(out)
PY

win() { run "$ANDROMEDA" windows --json | jq -c '[.. | objects | select((.app_id? // "") | startswith("dev.andromeda."))][0] // empty'; }
mapped() { local w; w=$(win); [[ -n $w && $(jq .w <<< "$w") -gt 0 ]]; }
start() { # name binary args...
  NAME=$1 LOG=$OUT/$1.log
  shift
  [[ -x $1 ]] || { echo "skip $NAME: no $1"; return 1; }
  spawn env DBUS_SESSION_BUS_ADDRESS="$BUS_ADDRESS" HOME="$H" XDG_CONFIG_HOME="$H/.config" XDG_STATE_HOME="$H/.local/state" \
    XDG_CACHE_HOME="$H/.cache" LC_ALL=C.UTF-8 ANDROMEDA_LOG_LEVEL=debug DESK_FILES_GEOMETRY=1 ANDROMEDA_PLAYER_MPV_OPTIONS=ao=null \
    SHELL=/bin/sh PS1='$ ' "$@" > "$LOG" 2>&1
  PID=$!
  poll_for 10 mapped || { echo "no window: $NAME"; tail -5 "$LOG"; stop; return 1; }
  run "$ANDROMEDA" msg window-float-toggle > /dev/null 2>&1
  sleep 1.5
}
gone() { ! mapped; }
stop() { kill "$PID" 2> /dev/null; wait "$PID" 2> /dev/null; poll_for 5 gone; }
width() { # as files_layout.sh; an app that has a larger least width stays there
  local want=$1 now before px=1440 frac
  for _ in 1 2 3 4 5; do
    now=$(win | jq '.w | floor')
    ((now >= want - 8 && now <= want + 8)) && break
    frac=$(awk -v d=$((want - now)) -v p=$px 'BEGIN {f = d / p; if (f > 0.9) f = 0.9; if (f < -0.9) f = -0.9; printf "%+.4f", f}')
    before=$now
    run "$ANDROMEDA" msg "window-modify-width-right:$frac" > /dev/null
    changed() { [[ $(win | jq '.w | floor') -ne $before ]]; }
    poll_for 2 changed || break
    run "$ANDROMEDA" settle > /dev/null
    now=$(win | jq '.w | floor')
    ((now != before)) && px=$(awk -v d=$((now - before)) -v f="$frac" 'BEGIN {printf "%d", d / f}')
  done
}
top() { # shot of the top of the window
  sleep 0.8
  run "$ANDROMEDA" settle > /dev/null
  local x y w h
  read -r x y w h <<< "$(win | jq -r '[.x, .y, .w, .h] | map(floor) | @tsv')"
  ((h > 170)) && h=170
  run grim -g "$x,$y ${w}x$h" "$OUT/$1.png" && echo "shot $1 ${w}"
}
both() { width 1200; top "$NAME-wide"; width 520; top "$NAME-narrow"; }

A=$ROOT/apps
LONG="Holiday pictures from the mountains and the lakes"
mkdir -p "$H/$LONG"
tab_at() { run wtype -s 200 -M ctrl -k t -m ctrl; sleep 0.8; run wtype -s 200 -M ctrl -k l -m ctrl; sleep 0.6; run wtype -s 200 "$1" -s 200 -k Return; sleep 1; }
if start files "$A/files/build/andromeda-files" "$H"; then
  both
  width 1200
  run wtype -s 200 -M ctrl -k t -m ctrl; sleep 0.8; top files-two-tabs-wide
  width 520; top files-two-tabs-narrow
  run wtype -s 200 -M ctrl -k w -m ctrl; sleep 0.8
  width 1200
  for f in Documents Downloads "$LONG"; do tab_at "$H/$f"; done
  top files-four-tabs-wide
  width 520; top files-four-tabs-narrow
  grep -E "geometry tab|tab new|location" "$LOG" | tail -60
  stop
fi
if start files "$A/files/build/andromeda-files" "$H"; then
  width 520
  run wtype -s 200 -M ctrl -k l -m ctrl; sleep 0.6; run wtype -s 200 "$H/Documents" -s 200 -k Return; sleep 1; top files-folder-opened-narrow
  run wtype -s 200 -M alt -k Left -m alt; sleep 1
  run wtype -s 200 -M ctrl -k f -m ctrl; top files-search-opened-narrow
  run wtype -s 200 doc; top files-search-narrow
  width 1200; top files-search-wide
  stop
fi
echo done; exit 0
if start photos "$A/files/build/andromeda-files" --action=gallery; then both; stop; fi
if start viewer "$A/viewer/build/andromeda-viewer" "$H/Documents/Report.pdf"; then both; stop; fi
if start editor "$A/editor/build/andromeda-editor" "$H/Documents/notes.md"; then both; stop; fi
if start terminal "$A/terminal/build/andromeda-terminal"; then
  both
  width 1200; run wtype -M ctrl -M shift -k d -m shift -m ctrl; sleep 1; top terminal-split-wide
  stop
fi
if start store "$A/store/build/andromeda-app-store"; then both; stop; fi
if start time "$A/time/build/andromeda-time"; then both; stop; fi
if start player "$A/player/build/andromeda-player"; then both; stop; fi
if start calculator "$A/calculator/build/andromeda-calculator"; then both; stop; fi
echo "done"
