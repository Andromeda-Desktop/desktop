#!/usr/bin/env bash
# Quick Look (andromeda-preview) walkthrough from Files: one file of each kind, states, walking, keys.
# CASE = kinds | walk | keys | multi. Headless 1280x720, clean home.
set -euo pipefail
WT=$(cd "$(dirname "$0")/../../../.." && pwd -P)
OUT=${OUT:-$(pwd)/artifacts/ql-audit/$CASE}
export ANDROMEDA=${ANDROMEDA:-/usr/bin/andromeda}
source "$WT/tests/e2e/lib.sh"
FILES_APP=${FILES_APP:-/usr/bin/andromeda-files}
rm -rf "$OUT"; mkdir -p "$OUT"
trap 'chmod -R u+rwX "$RUNTIME" 2> /dev/null; rm_runtime' EXIT
boot_headless 1
H=$RUNTIME/home; D=$H/samples; mkdir -p "$H/.config" "$D/h-folder/sub"
magick -size 1600x900 gradient:'#3a6ea5-#f4d35e' -fill white -pointsize 90 -gravity center -annotate 0 'landscape' "$D/a-photo.jpg"
magick -size 900x1600 gradient:'#2d6a4f-#b7e4c7' -fill white -pointsize 90 -gravity center -annotate 0 'portrait' "$D/b-portrait.jpg"
python3 -I - "$D/c-report.pdf" <<'PY'
import cairo, sys
s = cairo.PDFSurface(sys.argv[1], 595, 842); c = cairo.Context(s)
for i in range(5):
    c.set_font_size(40); c.move_to(60, 120); c.show_text(f"Page {i + 1} of 5"); c.show_page()
s.finish()
PY
ffmpeg -loglevel error -f lavfi -i testsrc=size=1280x720:rate=30:duration=6 -f lavfi -i sine=f=440:d=6 -shortest -c:v libx264 -pix_fmt yuv420p "$D/d-clip.mp4"
ffmpeg -loglevel error -f lavfi -i sine=f=330:d=20 -c:a libvorbis "$D/e-tone.ogg"
printf 'import sys\n\n\ndef main(argv):\n    """Print the arguments."""\n    for i, a in enumerate(argv):\n        print(f"{i}: {a}")\n\n\nif __name__ == "__main__":\n    main(sys.argv)\n' > "$D/f-script.py"
cp "$(fc-list : file | grep -m1 -i '\.ttf' | cut -d: -f1)" "$D/g-font.ttf"
for i in 1 2 3; do echo "note $i" > "$D/h-folder/note$i.txt"; done
(cd "$D/h-folder" && zip -q -r ../i-archive.zip .)
head -c 4096 /dev/urandom > "$D/j-blob.bin"
echo secret > "$D/k-locked.txt"; chmod 000 "$D/k-locked.txt"
printf '# Notes\n\nSome *markdown* with a [link](https://example.com).\n\n- one\n- two\n' > "$D/l-notes.md"
head -c 300 /dev/urandom > "$D/m-broken.jpg"
ENV=(env DBUS_SESSION_BUS_ADDRESS="$BUS_ADDRESS" HOME="$H" XDG_DATA_HOME="$H/.local/share" XDG_STATE_HOME="$H/.local/state"
  XDG_CONFIG_HOME="$H/.config" XDG_CACHE_HOME="$H/.cache" WAYLAND_DISPLAY="$RUNTIME/wayland-0" XDG_RUNTIME_DIR="$RUNTIME")
has() { run "$ANDROMEDA" windows --json | jq -e --arg a "$1" '[.. | objects | select(.app_id? == $a)] | length > 0' > /dev/null; }
key() { run wtype "$@"; sleep 0.5; }
snap() { sleep "${2:-1.2}"; shot "$1"; echo "shot $1" >> "$OUT/result.txt"; }
note() { echo "$*" | tee -a "$OUT/result.txt"; }
apps() { run "$ANDROMEDA" windows --json | jq -r '[.. | objects | select(.app_id?) | "\(.app_id) \(.title // "")"] | join(" | ")'; }
# The private test bus has no service directories: start the previewer that Files asks for.
(run "${ENV[@]}" ANDROMEDA_LOG_LEVEL=debug "${PREVIEW_APP:-/usr/bin/andromeda-preview}" >> "$OUT/preview.log" 2>&1 &)
wait_for "no previewer on the bus" busctl --address="$BUS_ADDRESS" status org.gnome.NautilusPreviewer
(run "${ENV[@]}" ANDROMEDA_LOG_LEVEL=debug "$FILES_APP" "$D" >> "$OUT/files.log" 2>&1 &)
wait_for "no Files window" has dev.andromeda.Files; sleep 2; snap folder
pick() { key -k Escape; sleep 1.1; run wtype "$1"; sleep 1.2; }

case $CASE in
  kinds)
    for f in a-photo b-portrait c-report d-clip e-tone f-script g-font h-folder i-archive j-blob k-locked l-notes m-broken; do
      pick "${f:0:1}"; key -k space; snap "$f" 2; note "$f: $(apps)"; key -k space; sleep 0.8
    done ;;
  walk)
    pick a; key -k space; snap walk-0 2
    for i in 1 2 3 4 5 6; do key -k Right; snap "walk-$i" 1.5; done
    key -k Left; snap walk-back 1.5 ;;
  keys)
    pick c; key -k space; sleep 2; key -k Next; snap pdf-pgdn; key -M ctrl -k equal -m ctrl; snap pdf-zoom
    key -k f; snap pdf-f 1.5; key -k Escape; snap pdf-escape
    pick d; key -k space; sleep 2; snap video; key -k k; snap video-k 1.5; key -k space; snap video-space
    pick a; key -k space; sleep 2; key -k Return; snap enter 3; note "after Enter: $(apps)" ;;
  multi)
    pick a; run wtype -M shift -k Down -k Down -m shift; sleep 0.5; key -k space; snap multi-0 2
    key -k Right; snap multi-1 1.5; key -k Right; snap multi-2 1.5; key -k Right; snap multi-3 1.5 ;;
esac
