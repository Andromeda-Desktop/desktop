#!/usr/bin/env bash
# Walks the first-login setup wizard with real pointer clicks: Welcome -> Bring your setup -> Appearance -> Layout ->
# Keyboard -> [Time Zone] -> [Phone,
# Set Up Later] -> [Default Apps] -> Search -> Back to Keyboard -> Search -> Software update (the check fails) -> Done.
# Checks the page after each click from the shell log and that Done writes the completion marker.
# Needs NOCTALIA (absolute). UI_SCALE=1.25 runs it at that scale.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
OUT=${OUT:-/tmp/andromeda-e2e/setup_wizard_flow}
UI_SCALE=${UI_SCALE:-1}
source "$(dirname "$0")/lib.sh"
export POINTER=${POINTER:-$ROOT/compositor/build-debug/tests/pointer-client} UI_SCALE

boot_headless 1
sed -i 's/setup_wizard_enabled = false/setup_wizard_enabled = true/' "$RUNTIME/home/.config/andromeda/shell/config.toml"
printf '\n[accessibility]\nui_scale = %s\n' "$UI_SCALE" >> "$RUNTIME/home/.config/andromeda/shell/config.toml"
# A software update check that always fails, so the run needs no network and proves a failed step does not block.
mkdir -p "$RUNTIME/bin"
printf '#!/bin/sh\necho "==> ERROR: Cannot fetch updates" >&2\nexit 1\n' > "$RUNTIME/bin/checkupdates"
chmod +x "$RUNTIME/bin/checkupdates"
export PATH=$RUNTIME/bin:$PATH

with_noctalia '
  fail() { echo "FAIL: $*" >&2; tail -n 20 "$OUT/noctalia.log" >&2; exit 1; }
  # wait_page NAME: the wizard logged "page NAME" as its newest page line within 5 s.
  wait_page() {
    page_is() { [[ $(grep -o "page [a-z]*" "$OUT/noctalia.log" | tail -n 1) == "page $1" ]]; }
    poll_for 5 page_is "$1" && return 0
    fail "expected page $1, log has: $(grep -o "page [a-z]*" "$OUT/noctalia.log" | tail -n 1)"
  }
  click() { "$POINTER" 1280 720 move "$1" "$footer" click 272 > /dev/null; sleep 0.4; }
  # Offsets in points x 100, so they follow UI_SCALE: primary is at least 96 wide, Set Up Later sits 8 left of it.
  pct=$(awk -v s="$UI_SCALE" "BEGIN { print int(s * 100) }")
  lead() { click $((left + 20 * pct / 100)); }
  primary() { click $((right - 40 * pct / 100)); }
  later() { click $((right - 160 * pct / 100)); }

  wait_page welcome
  # The page line comes before the first frame; a click before the panel maps is lost.
  poll_for 10 grep -q "panel \"setup-wizard\" open to first frame" "$OUT/noctalia.log" || true
  sleep 1
  grim "$OUT/welcome.png"
  # The sheet is 640 x 560, less high on a short screen; the rest of its layer is the shadow. Footer buttons are 24 in,
  # 32 high; "Set up as new" is 100 below the middle of the sheet.
  read -r left right footer fresh < <("$ANDROMEDA" layers --json | jq -r --argjson s "$UI_SCALE" \
    ".[] | select(.namespace == \"andromeda-panel\") | ((.w - 640 * \$s) / 2) as \$m | (.x + \$m) as \$l |
     ([560 * \$s, .h - 2 * \$m] | min) as \$h | (.y + \$m + \$h) as \$b |
     \"\(\$l + 24 * \$s | floor) \(\$l + 640 * \$s - 24 * \$s | floor) \(\$b - 40 * \$s | floor) \(\$b - \$h / 2 + 100 * \$s | floor)\"")
  [[ -n $fresh ]] || fail "no andromeda-panel layer"
  # last_page: the newest page line. reach CLICK TARGET: after the click, step over the pages that show only with
  # their backend (Time Zone: timedated; Phone: the Link unit; Default Apps: two apps per role) until TARGET, 5 s each.
  last_page() { grep -o "page [a-z]*" "$OUT/noctalia.log" | tail -n 1 | cut -d" " -f2; }
  reach() {
    local click=$1 target=$2 before page
    before=$(grep -c "page " "$OUT/noctalia.log")
    $click
    for _ in $(seq 50); do
      page=$(last_page)
      if (( $(grep -c "page " "$OUT/noctalia.log") > before )); then
        [[ $page == "$target" ]] && return 0
        case $page in
          timezone | apps) before=$(grep -c "page " "$OUT/noctalia.log"); $click ;;
          phone) before=$(grep -c "page " "$OUT/noctalia.log"); [[ $click == lead ]] && lead || later ;;
        esac
      fi
      sleep 0.1
    done
    fail "expected page $target, log has: page $page"
  }
  primary; wait_page bring
  "$POINTER" 1280 720 move $((left + 280 * pct / 100)) "$fresh" click 272 > /dev/null; sleep 0.4
  wait_page appearance
  reach primary layout
  reach primary keyboard
  reach primary search
  reach lead keyboard
  reach primary search
  primary; wait_page update
  sleep 1
  grim "$OUT/update.png"
  primary; wait_page done
  # The tip names what opens Control Center: its icon, not the clock, which opens the calendar.
  # Only the sheet is read, as the whole screen takes the reader seconds a time, and only its near-white text stays: on
  # glass over the wallpaper the reader misses most words.
  tip() {
    grim -g "$left,$((footer - 500 * pct / 100)) $((right - left))x$((460 * pct / 100))" "$OUT/done.png" &&
      magick "$OUT/done.png" -colorspace Gray -resize 300% -negate -threshold 35% "$OUT/done-ocr.png" &&
      tesseract "$OUT/done-ocr.png" - --psm 11 2> /dev/null | grep -qi "icon in the system bar"
  }
  poll_for 10 tip || fail "the last page does not say how to open Control Center"
  ! find "$HOME" -name .setup-complete | grep -q . || fail "marker written before Done"
  primary
  WAIT_S=5 wait_for "Done did not finish the wizard" grep -q "setup complete" "$OUT/noctalia.log"
  find "$HOME" -name .setup-complete | grep -q . || fail "no completion marker"
  echo PASS
'
