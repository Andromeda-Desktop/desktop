#!/usr/bin/env bash
# On a date button, wheel browses months, click selects a date. The agenda still scrolls separately.
set -euo pipefail
# Set NEPALI=true to replay the same behavior on the Bikram Sambat calendar.
for tool in magick tesseract; do
  command -v "$tool" >/dev/null || { echo "SKIP: $tool is required to read the calendar"; exit 77; }
done
tesseract --list-langs 2>/dev/null | grep -qx eng || { echo "SKIP: missing English OCR data"; exit 77; }

OUT=${OUT:-$(pwd)/artifacts/calendar-wheel}
source "$(dirname "$0")/lib.sh"
export POINTER=$ROOT/compositor/build-debug/tests/pointer-client
export AGENDA_OCR=$ROOT/tests/e2e/calendar_output_ocr.py
export LC_ALL=C TZ=UTC
boot_headless 1

# Timed events with a deterministic order and unique first/last visible rows.
CAL="$RUNTIME/calendars/wheel"
mkdir -p "$CAL"
printf "wheel\n" > "$CAL/displayname"
day=$(date +%Y%m%d)
for n in $(seq -w 01 12); do
  name="Robin $n"
  [[ $n != 01 ]] || name="Golden Pelican"
  [[ $n != 12 ]] || name="Indigo Leopard"
  printf "BEGIN:VCALENDAR\r\nVERSION:2.0\r\nPRODID:-//wheel//EN\r\nBEGIN:VEVENT\r\nUID:wheel-%s@local\r\nDTSTAMP:%sT000000Z\r\nDTSTART:%sT10%s00Z\r\nDTEND:%sT120000Z\r\nSUMMARY:%s\r\nEND:VEVENT\r\nEND:VCALENDAR\r\n" \
    "$n" "$day" "$day" "$n" "$day" "$name" > "$CAL/wheel-$n.ics"
done
printf '\n[calendar]\nenabled = true\n\n[calendar.account.local]\ntype = "vdir"\npath = "%s"\n' \
  "$RUNTIME/calendars" >> "$RUNTIME/home/.config/andromeda/shell/config.toml"

cat >> "$RUNTIME/home/.config/andromeda/shell/config.toml" <<TOML

[control_center.calendar]
nepali_calendar = ${NEPALI:-false}
show_events_card = true
show_week_numbers = false

[bar.main]
position = "top"
thickness = 40
padding = 6
margin_ends = 0
margin_edge = 0
shadow = false
islands = false
start = []
center = ["clock"]
end = []

TOML

with_noctalia '
  fail() { echo "FAIL: $*" >&2; exit 1; }
  calendar_rect() {
    "$NOCTALIA" msg panel-rect
  }
  opened() {
    [[ $("$NOCTALIA" msg panel-state) == calendar && $(calendar_rect) != none ]]
  }
  sheet_has() {
    local x y width height crop region=${3:-month}
    read -r x y width height _ < <(calendar_rect)
    stable_grim -g "$x,$y ${width}x$height" "$OUT/$1.png" || return 1
    if [[ $region == month ]]; then
      # Crop the month heading so OCR does not try to segment the grid as paragraphs.
      magick "$OUT/$1.png" -crop "$((width * 2 / 3))x40+9+10" +repage -colorspace gray -normalize \
        -resize 350% -bordercolor white -border 12 "$OUT/$1-month.png"
      tesseract "$OUT/$1-month.png" "$OUT/$1-month" --psm 6 2>/dev/null
    else
      # Past events draw dimmed and the glass tone follows the backdrop: read the agenda ink, not a fixed gray level.
      python3 "$AGENDA_OCR" "$OUT/$1.png" "$OUT/$1" || return 1
      tesseract "$OUT/$1-agenda.png" stdout --psm 6 > "$OUT/$1-agenda.txt" 2>/dev/null || return 1
      tesseract "$OUT/$1-agenda-tight.png" stdout --psm 6 >> "$OUT/$1-agenda.txt" 2>/dev/null || return 1
    fi
    grep -Fiq "$2" "$OUT/$1-$region.txt"
  }
  see() {
    wait_for "expected $2 in $1 ${3:-month} capture" sheet_has "$@"
  }

  "$POINTER" 1280 720 move 640 20 click 272 >/dev/null
  wait_for "Calendar did not open" opened
  settle_shell
  WAIT_S=20 wait_for "first agenda event is not visible" sheet_has initial Pelican agenda
  month() {
    sheet_has "$1" "20" || return 1
    grep -Eio "[A-Za-z]+ 20[0-9]{2}" "$OUT/$1-month.txt" | head -n 1
  }
  current=$(month today) || fail "cannot read current month"
  read -r x y width height _ < <(calendar_rect)
  if sheet_has initial Leopard agenda; then fail "last event already visible"; fi
  moves=()
  for _ in $(seq 20); do moves+=(notch 1); done
  # The last row of the agenda, over the timer card.
  "$POINTER" 1280 720 move "$((x + 120))" "$((y + height - 130))" "${moves[@]}" >/dev/null
  settle_shell
  see scrolled Leopard agenda
  see scrolled "$current"

  # Use the arrow as an oracle: a single notch must not skip more than one month.
  "$POINTER" 1280 720 move "$((x + width - 28))" "$((y + 29))" click 272 >/dev/null
  settle_shell
  following=$(month next) || fail "cannot read next month"
  [[ $current != "$following" ]] || fail "Next Month did not advance"
  echo "Agenda scrolling and Next Month OK: $current -> $following"

  # Hit the middle day button in the third week at the default scale.
  read -r x y width height _ < <(calendar_rect)
  day() { "$POINTER" 1280 720 move "$((x + width / 2))" "$((y + 172))" "$@" >/dev/null; settle_shell; }
  # The heading updates at slide start. A click during that frame could still hit the old month.
  still_grid() {
    stable_grim -g "$x,$y ${width}x316" "$OUT/$1-grid.png"
  }
  still_grid next
  day notch -1
  still_grid back
  previous=$(month back) || fail "cannot read month after wheel up"
  echo "Wheel up on day: $following -> $previous; expected $current"
  [[ $previous == "$current" ]] || fail "wheel over day did not return to current month"
  day notch 1
  still_grid forward
  see forward "$following"

  day click 272
  see selected "$following"
  collapsed() {
    local left top w h
    read -r left top w h _ < <(calendar_rect)
    [[ $h -gt 0 && $h -lt $height ]]
  }
  wait_for "selecting a future day did not collapse the agenda" collapsed
  echo "Day click OK"

  # The exposed card padding still browses months; the header buttons remain clickable.
  "$POINTER" 1280 720 move "$((x + 6))" "$((y + 166))" notch -1 >/dev/null
  settle_shell
  still_grid padding
  see padding "$current"
  "$POINTER" 1280 720 move "$((x + width - 28))" "$((y + 29))" click 272 >/dev/null
  settle_shell
  still_grid arrow
  see arrow "$following"
'
echo "PASS: Calendar browses either direction over the day grid"

