#!/usr/bin/env bash
# Move the clock's month sheet between two outputs without closing or forgetting its browsed month.
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/calendar-output}
source "$(dirname "$0")/lib.sh"
export POINTER=$ROOT/compositor/build-debug/tests/pointer-client
export AGENDA_OCR=$ROOT/tests/e2e/calendar_output_ocr.py
export LC_ALL=C TZ=UTC
export CALENDAR_OUTPUT_SYSTEM=${1:-gregorian}
case $CALENDAR_OUTPUT_SYSTEM in
  gregorian) nepali=false ;;
  nepali) nepali=true ;;
  *) echo "Usage: $0 [gregorian|nepali]" >&2; exit 2 ;;
esac
boot_headless 2

# Timed events with a deterministic order and unique first/last visible rows.
CAL="$RUNTIME/calendars/w09"
mkdir -p "$CAL"
printf "W09\n" > "$CAL/displayname"
write_event() {
  local id=$1 day=$2 minute=$3 title=$4
  printf "BEGIN:VCALENDAR\r\nVERSION:2.0\r\nPRODID:-//W09//EN\r\nBEGIN:VEVENT\r\nUID:w09-%s@local\r\nDTSTAMP:%sT000000Z\r\nDTSTART:%sT10%s00Z\r\nDTEND:%sT120000Z\r\nSUMMARY:%s\r\nEND:VEVENT\r\nEND:VCALENDAR\r\n" \
    "$id" "$day" "$day" "$minute" "$day" "$title" > "$CAL/w09-$id.ics"
}
# Today and the date reached by Right must render measurably different agendas.
write_event today "$(date +%Y%m%d)" 00 "Golden Pelican"
day=$(date -d tomorrow +%Y%m%d)
for n in $(seq -w 01 12); do
  name="Robin $n"
  [[ $n != 01 ]] || name="Amber Ocelot"
  [[ $n != 12 ]] || name="Indigo Leopard"
  write_event "$n" "$day" "$n" "$name"
done
printf '\n[calendar]\nenabled = true\n\n[calendar.account.local]\ntype = "vdir"\npath = "%s"\n' \
  "$RUNTIME/calendars" >> "$RUNTIME/home/.config/andromeda/shell/config.toml"

cat >> "$RUNTIME/home/.config/andromeda/shell/config.toml" <<TOML

[control_center.calendar]
nepali_calendar = $nepali
show_events_card = true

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

# On this head the clock must genuinely anchor at the edge, not reuse center geometry from the other head.
[bar.main.monitor.HEADLESS-1]
center = []
end = ["clock"]
TOML

with_noctalia '
  layers() { "$ANDROMEDA" layers --json; }
  fail() { echo "FAIL: $*" >&2; layers; exit 1; }
  bars() { layers | jq -c "[.[] | select(.namespace == \"andromeda-bar-main\" and .mapped)]"; }
  bars_ready() { bars | jq -e "length == 2 and ([.[].output] | sort) == [\"HEADLESS-1\", \"HEADLESS-2\"]" >/dev/null; }
  wait_for "missing clock bars" bars_ready
  bars > "$OUT/bars.json"
  click_clock() {
    local x y
    read -r x y < <(jq -r --arg output "$1" --argjson offset "$2" ".[] | select(.output == \$output) | [.x + \$offset, .y + (.h / 2 | floor)] | @tsv" "$OUT/bars.json")
    "$POINTER" 2560 720 move "$x" "$y" click 272 >/dev/null
  }
  panels() {
    layers | jq -c "[.[] | select((.namespace == \"andromeda-panel\" or .namespace == \"andromeda-attached-panel\") and .mapped)]"
  }
  calendar_rect() {
    local left top width height output bx by
    output=$(panels | jq -er ".[0].output")
    read -r bx by < <(jq -r --arg output "$output" ".[] | select(.output == \$output) | [.x, .y] | @tsv" "$OUT/bars.json")
    # The layer itself uses a tall slot; panel-rect reports the fitted visible card in output coordinates.
    read -r left top width height _ < <("$NOCTALIA" msg panel-rect)
    [[ "$left" != none && "$width" -gt 0 && "$height" -gt 0 ]]
    printf "%d %d %d %d\n" "$((left + bx))" "$((top + by))" "$width" "$height"
  }
  on_output() {
    [[ $("$NOCTALIA" msg panel-state) == calendar ]] &&
      panels | jq -e --arg target "$1" "map(.output) == [\$target]" >/dev/null
  }
  no_panel() { panels | jq -e "length == 0" >/dev/null; }
  expect() {
    wait_for "expected only one calendar on $1" on_output "$1"
    settle_shell
    on_output "$1" || fail "unstable calendar on $1"
    panels > "$OUT/$2.json"
    local origin
    origin=$(jq -r --arg output "$1" ".[] | select(.output == \$output) | .x" "$OUT/bars.json")
    jq -e --argjson origin "$origin" --argjson min "$3" --argjson max "$4" \
      ".[0] | .x - \$origin >= \$min and .x - \$origin <= \$max" "$OUT/$2.json" > /dev/null \
      || fail "wrong clock anchor on $1"
  }
  capture_sheet() {
    local x y width height
    read -r x y width height < <(calendar_rect)
    # The agenda scroll and the glass fades settle on springs: a frame taken before they stop differs by a pixel.
    stable_grim -g "$x,$y ${width}x$height" "$OUT/$1.png" >/dev/null || return 1
    printf "%d\n" "$width"
  }
  sheet_has() {
    local width region=${3:-month}
    width=$(capture_sheet "$1") || return 1
    if [[ $region == month ]]; then
      # Crop the month heading so OCR does not try to segment the grid as paragraphs.
      magick "$OUT/$1.png" -crop "$((width * 2 / 3))x40+9+10" +repage -colorspace gray -normalize \
        -resize 350% -bordercolor white -border 12 "$OUT/$1-month.png"
      tesseract "$OUT/$1-month.png" "$OUT/$1-month" --psm 6 2>/dev/null
    else
      # Calendar glass can vary with the backdrop. Keep evidence for both the
      # all-row crop and a smaller crop that avoids the glass seam.
      python3 "$AGENDA_OCR" "$OUT/$1.png" "$OUT/$1" || return 1
      tesseract "$OUT/$1-agenda.png" stdout --psm 6 > "$OUT/$1-agenda.txt" 2>/dev/null || return 1
      tesseract "$OUT/$1-agenda-tight.png" stdout --psm 6 >> "$OUT/$1-agenda.txt" 2>/dev/null || return 1
    fi
    grep -Fiq "$2" "$OUT/$1-$region.txt"
  }
  see() {
    wait_for "expected $2 in $1 ${3:-month} capture" sheet_has "$@"
  }

  same_ink() {
    local before=$1 after=$2
    shift 2
    python3 "$AGENDA_OCR" --match "$OUT/$before.png" "$OUT/$after.png" "$@" > "$OUT/$after-vs-$before-ink.txt"
  }
  capture_same_ink() {
    capture_sheet "$1" >/dev/null && same_ink "$2" "$1" "${@:3}"
  }
  month_label() {
    sheet_has "$1" ""
    grep -Eio "(Baisakh|Jestha|Asar|Shrawan|Bhadra|Asoj|Kartik|Mangsir|Poush|Magh|Falgun|Chaitra) 20[0-9]{2}" \
      "$OUT/$1-month.txt" | head -n 1
  }
  month_ready() { month_label "$1" >/dev/null; }

  click_clock HEADLESS-2 640
  expect HEADLESS-2 initial 325 650
  if [[ $CALENDAR_OUTPUT_SYSTEM == nepali ]]; then
    wait_for "expected Bikram Sambat heading" month_ready initial
    current=$(month_label initial)
  else
    current=$(date +%B)
    see initial "$current"
  fi
  WAIT_S=20 wait_for "first vdir event is not visible" sheet_has initial Pelican agenda

  # Exercise keyboard date selection, not only the visible month. An unselected date
  # must not show the other agenda just because it is in the same displayed month.
  # Amber is unique to tomorrow and remains readable in both calendar styles.
  if sheet_has initial Amber agenda; then fail "selected-day fixture visible before navigation"; fi
  wtype -k Right
  settle_shell
  see selected Amber agenda

  if [[ $CALENDAR_OUTPUT_SYSTEM == nepali ]]; then
    wait_for "expected Bikram Sambat selected month" month_ready selected
    selected_month=$(month_label selected)
  fi

  # The stock right button in the header advances the month without changing selected date.
  read -r x y width _ < <(calendar_rect)
  "$POINTER" 2560 720 move "$((x + width - 28))" "$((y + 29))" click 272 >/dev/null
  settle_shell
  if [[ $CALENDAR_OUTPUT_SYSTEM == nepali ]]; then
    month_changed() {
      local observed
      observed=$(month_label browsed) || return 1
      [[ $observed != "$selected_month" ]]
    }
    wait_for "month browsing did not change the displayed Bikram Sambat month" month_changed
  else
    following=$(date -d "$(date -d tomorrow +%Y-%m-01) +1 month" +%B)
    see browsed "$following"
  fi
  see browsed Amber agenda

  # Scroll the agenda independently of the month view. The bottom row cannot be seen at offset zero.
  if sheet_has browsed Leopard agenda; then fail "unscrolled agenda already shows its last row"; fi
  panels > "$OUT/browsed.json"
  read -r x y _ height < <(calendar_rect)
  moves=()
  for _ in $(seq 20); do moves+=(notch 1); done
  # The last row of the agenda, over the timer card.
  "$POINTER" 2560 720 move "$((x + 120))" "$((y + height - 130))" "${moves[@]}" >/dev/null
  settle_shell
  see scrolled Leopard agenda
  same_ink browsed scrolled month day || fail "agenda wheel changed the month or selected date"
  if same_ink scrolled browsed last; then fail "the last row looks the same before scrolling"; fi

  click_clock HEADLESS-1 1250
  expect HEADLESS-1 retarget 850 1000
  # Compare real glyphs with the same-run scrolled frame: the destination
  # glass changes the text contrast, even though the text and offset are equal.
  wait_for "retarget lost the month, selected date or scroll" capture_same_ink retarget scrolled month day last
  if same_ink initial retarget day; then fail "moving the sheet reverted the selected date to today"; fi

  "$NOCTALIA" msg panel-open calendar > /dev/null
  expect HEADLESS-1 socket 850 1000
  wait_for "source-less open lost the month, selected date or scroll" capture_same_ink socket scrolled month day last

  click_clock HEADLESS-1 1250
  wait_for "the local clock did not close the calendar" no_panel
  click_clock HEADLESS-2 640
  expect HEADLESS-2 reopened 325 650
  wait_for "fresh open did not reset to the initial month and today agenda" capture_same_ink reopened initial month day first
  if same_ink scrolled reopened day; then fail "fresh open retained the previous selected date"; fi
'
echo "PASS: ${CALENDAR_OUTPUT_SYSTEM} Calendar retains keyboard-selected date, browsed month and agenda scroll across clocks"
