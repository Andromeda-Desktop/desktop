#!/usr/bin/env bash
# Move the clock's month sheet between two outputs without closing or forgetting its browsed month.
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/calendar-output}
source "$(dirname "$0")/lib.sh"
export POINTER=$ROOT/compositor/build-debug/tests/pointer-client
export LC_ALL=C TZ=UTC
boot_headless 2

# Timed events with a deterministic order and unique first/last visible rows.
CAL="$RUNTIME/calendars/w09"
mkdir -p "$CAL"
printf "W09\n" > "$CAL/displayname"
day=$(date +%Y%m%d)
for n in $(seq -w 01 12); do
  name="Robin $n"
  [[ $n != 01 ]] || name="Golden Pelican"
  [[ $n != 12 ]] || name="Indigo Leopard"
  printf "BEGIN:VCALENDAR\r\nVERSION:2.0\r\nPRODID:-//W09//EN\r\nBEGIN:VEVENT\r\nUID:w09-%s@local\r\nDTSTAMP:%sT000000Z\r\nDTSTART:%sT10%s00Z\r\nDTEND:%sT120000Z\r\nSUMMARY:%s\r\nEND:VEVENT\r\nEND:VCALENDAR\r\n" \
    "$n" "$day" "$day" "$n" "$day" "$name" > "$CAL/w09-$n.ics"
done
printf '\n[calendar]\nenabled = true\n\n[calendar.account.local]\ntype = "vdir"\npath = "%s"\n' \
  "$RUNTIME/calendars" >> "$RUNTIME/home/.config/andromeda/shell/config.toml"

cat >> "$RUNTIME/home/.config/andromeda/shell/config.toml" <<'TOML'

[control_center.calendar]
nepali_calendar = true
hide_past_events = false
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
  bars() { layers | jq -c "[.[] | select(.namespace == \"noctalia-bar-main\" and .mapped)]"; }
  bars_ready() { bars | jq -e "length == 2 and ([.[].output] | sort) == [\"HEADLESS-1\", \"HEADLESS-2\"]" >/dev/null; }
  wait_for "missing clock bars" bars_ready
  bars > "$OUT/bars.json"
  click_clock() {
    local x y
    read -r x y < <(jq -r --arg output "$1" --argjson offset "$2" ".[] | select(.output == \$output) | [.x + \$offset, .y + (.h / 2 | floor)] | @tsv" "$OUT/bars.json")
    "$POINTER" 2560 720 move "$x" "$y" click 272 >/dev/null
  }
  panels() {
    layers | jq -c "[.[] | select((.namespace == \"noctalia-panel\" or .namespace == \"noctalia-attached-panel\") and .mapped)]"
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
  sheet_has() {
    local x y width height crop region=${3:-month}
    read -r x y width height < <(calendar_rect)
    grim -g "$x,$y ${width}x$height" "$OUT/$1.png"
    if [[ $region == month ]]; then
      # Crop the month heading so OCR does not try to segment the grid as paragraphs.
      magick "$OUT/$1.png" -crop "$((width * 2 / 3))x40+9+10" +repage -colorspace gray -normalize \
        -resize 350% -bordercolor white -border 12 "$OUT/$1-month.png"
      tesseract "$OUT/$1-month.png" "$OUT/$1-month" --psm 6 2>/dev/null
    else
      # The event text is dark on glass. Normalize it separately from the heading.
      crop="$((width - 45))x130+8+$((height - 139))"
      magick "$OUT/$1.png" -crop "$crop" +repage -colorspace gray -threshold 35% \
        -resize 350% -bordercolor white -border 12 "$OUT/$1-agenda.png"
      tesseract "$OUT/$1-agenda.png" "$OUT/$1-agenda" --psm 6 2>/dev/null
    fi
    grep -Fiq "$2" "$OUT/$1-$region.txt"
  }
  see() {
    wait_for "expected $2 in $1 ${3:-month} capture" sheet_has "$@"
  }

  month_label() {
    grep -Eio "(Baisakh|Jestha|Asar|Shrawan|Bhadra|Asoj|Kartik|Mangsir|Poush|Magh|Falgun|Chaitra) 20[0-9]{2}" "$OUT/$1-month.txt" | head -n 1
  }
  click_clock HEADLESS-2 640
  expect HEADLESS-2 initial 325 650
  WAIT_S=20 wait_for "first vdir event is not visible" sheet_has initial Pelican agenda
  sheet_has initial "20" || fail "expected Nepali month header"
  current=$(month_label initial) || fail "Bikram Sambat month header expected"

  # The stock right button in the header advances the month.
  read -r x y width _ < <(calendar_rect)
  "$POINTER" 2560 720 move "$((x + width - 28))" "$((y + 29))" click 272 >/dev/null
  settle_shell
  month_changed() {
    sheet_has initial "20" || return 1
    local month
    month=$(month_label initial) || return 1
    [[ $month != "$current" ]]
  }
  wait_for "Nepali month browse did not change the month" month_changed
  following=$(month_label initial)

  # Scroll the agenda independently of the month view. The bottom row cannot be seen at offset zero.
  if sheet_has initial Leopard agenda; then fail "unscrolled agenda already shows its last row"; fi
  panels > "$OUT/initial.json"
  read -r x y _ height < <(calendar_rect)
  moves=()
  for _ in $(seq 20); do moves+=(notch 1); done
  "$POINTER" 2560 720 move "$((x + 120))" "$((y + height - 38))" "${moves[@]}" >/dev/null
  settle_shell
  see initial Leopard agenda

  click_clock HEADLESS-1 1250
  expect HEADLESS-1 retarget 850 1000
  see retarget "$following"
  see retarget Leopard agenda

  "$NOCTALIA" msg panel-open calendar > /dev/null
  expect HEADLESS-1 socket 850 1000
  see socket "$following"
  see socket Leopard agenda

  click_clock HEADLESS-1 1250
  wait_for "the local clock did not close the calendar" no_panel
  click_clock HEADLESS-2 640
  expect HEADLESS-2 reopened 325 650
  see reopened "$current"
  see reopened Pelican agenda
'
echo "PASS: the Calendar follows its clock, keeps the browsed month and still dismisses locally"
