#!/usr/bin/env bash
# The shell's worker thread starts with work and exits when idle. A vdir calendar with one event today and a directory
# of three wallpapers are configured: the calendar tab shows the event (read back with tesseract), the Wallpaper app
# starts on a "dsk-worker" thread and lists the images, and 40 s after both close no such thread is left in the shell.
# An app installed then starts a fresh worker, and Wallpaper lists a fourth image. Writes calendar.png, calendar.txt, wallpaper.png,
# wallpaper-rescan.png, and threads.txt to $OUT (default ./artifacts/idle-workers-on-demand).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/idle-workers-on-demand}
source "$(dirname "$0")/lib.sh"
export AGENDA_OCR=$ROOT/tests/e2e/calendar_output_ocr.py
boot_headless 1
install_wallpaper_app
rm -f "$OUT"/*.png "$OUT"/*.txt

CAL=$RUNTIME/calendars/personal
mkdir -p "$CAL" "$RUNTIME/walls"
echo "Personal" > "$CAL/displayname"
START=$(date -u -d "+2 hours" +%Y%m%dT%H0000Z)
END=$(date -u -d "+3 hours" +%Y%m%dT%H0000Z)
printf 'BEGIN:VCALENDAR\r\nVERSION:2.0\r\nPRODID:-//e2e//EN\r\nBEGIN:VEVENT\r\nUID:e2e-1@local\r\nDTSTAMP:%s\r\nDTSTART:%s\r\nDTEND:%s\r\nSUMMARY:Quarterly Pelican Review\r\nEND:VEVENT\r\nEND:VCALENDAR\r\n' \
  "$START" "$START" "$END" > "$CAL/e2e-1.ics"
for colour in red green blue; do magick -size 640x360 "xc:$colour" "$RUNTIME/walls/$colour.png"; done
cat >> "$RUNTIME/home/.config/andromeda/shell/config.toml" <<TOML

[calendar]
enabled = true

[calendar.account.local]
type = "vdir"
path = "$RUNTIME/calendars"

[wallpaper]
directory = "$RUNTIME/walls"
TOML

with_noctalia '
  fail() { echo "FAIL: $*" >&2; exit 1; }
  msg() { "$NOCTALIA" msg "$@" 2>&1 || true; }
  pid=$(pgrep -f "^$NOCTALIA\$" | head -1)
  workers() { awk "\$0 == \"dsk-worker\" {n++} END {print n + 0}" /proc/$pid/task/*/comm; }

  msg panel-open control-center calendar > /dev/null
  event_shown() {
    local x y width height crop
    read -r x y width height _ < <("$NOCTALIA" msg panel-rect)
    [[ $x != none ]] || return 1
    stable_grim -g "$x,$y ${width}x$height" "$OUT/calendar.png"
    python3 "$AGENDA_OCR" "$OUT/calendar.png" "$OUT/calendar"
    for crop in agenda agenda-tight; do tesseract "$OUT/calendar-$crop.png" - --psm 6 2> /dev/null; done > "$OUT/calendar.txt"
    grep -q "Pelican" "$OUT/calendar.txt"
  }
  poll_for 10 event_shown || fail "calendar event not shown: $(tr "\n" " " < "$OUT/calendar.txt")"
  msg panel-close > /dev/null

  works() { (( $(workers) >= 1 )); }
  lists() { # PICTURE WORD: Wallpaper is on the screen with that name in it
    stable_grim "$OUT/$1.png"
    magick "$OUT/$1.png" -resize 200% "$OUT/$1-ocr.png" # at 1x the reader takes one letter for another
    tesseract "$OUT/$1-ocr.png" - 2> /dev/null | grep -q "$2"
  }
  msg panel-open wallpaper > /dev/null
  poll_for 5 works || fail "no worker started to launch Wallpaper"
  busy=$(workers)
  poll_for 10 lists wallpaper blue || fail "Wallpaper does not list the pictures"
  "$ANDROMEDA" msg "window-close:$("$ANDROMEDA" windows --json | jq -r ".[0].id")" > /dev/null
  no_window() { [[ $("$ANDROMEDA" windows --json | jq length) == 0 ]]; }
  poll_for 5 no_window || fail "the Wallpaper window did not close"

  sleep 40 # real time: past the 30 s idle exit
  idle=$(workers)
  { echo "busy=$busy idle=$idle"; cat /proc/$pid/task/*/comm | sort | uniq -c | sort -rn; } > "$OUT/threads.txt"
  (( idle == 0 )) || fail "$idle dsk-worker threads idle, want none"

  # A new app makes the shell read its app folders again, on the worker.
  printf "[Desktop Entry]\nType=Application\nName=Fresh\nExec=true\n" > "$RUNTIME/home/.local/share/applications/fresh.desktop"
  poll_for 5 works || fail "no worker started again after the first one exited"

  # Named to come before the others: the names of the second row are below the edge of the window.
  magick -size 640x360 xc:yellow "$RUNTIME/walls/amber.png"
  msg panel-open wallpaper > /dev/null
  poll_for 10 lists wallpaper-rescan amber || fail "Wallpaper does not list the new picture"
'
cat "$OUT/threads.txt"
echo "PASS; artifacts: $OUT"
