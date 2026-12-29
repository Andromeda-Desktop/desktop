#!/usr/bin/env bash
# The interface size reaches everything: the bar, every Settings page, the launcher and the panels are opened at size 1
# and at 1.5. Fails when a text or a symbol that shows in both runs keeps its size on screen, or grows twice. Writes the
# sizes of both runs to $OUT (default ./artifacts/ui-scale-text). A third run at 1.1, the size people get, on a small
# screen, also opens the shelf: it fails when a window or panel cuts off a text, a symbol or a control, or lays one over
# another.
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/ui-scale-text}
source "$(dirname "$0")/lib.sh"
export DESK_TEXT_SIZES=1 ANDROMEDA_LOG_PRIVATE=1
SHOWN=$OUT
one_run() { # one_run SIZE
  [[ $1 != 1.1 ]] || export DESK_LAYOUT_STRICT=1
  boot_headless 1
  # The screen grows with the interface, so the two runs that are compared have room for the same layout.
  printf '\n[output.HEADLESS-1]\nmode = "%s@60"\n' "$(case $1 in 1.0) echo 1920x1080 ;; 1.1) echo 1280x720 ;; *) echo 2880x1620 ;; esac)" >> "$RUNTIME/andromeda.toml"
  printf '\n[weather]\nenabled = false\n\n[accessibility]\nui_scale = %s\n' "$1" >> "$RUNTIME/home/.config/andromeda/shell/config.toml"
  with_noctalia '
    seen() { settle_shell; stable_grim "$OUT/$1.png"; }
    # The graphics tile joins with a later reading, where the computer has one.
    stats_drew() {
      grep -q "panel \"stats\" open to first frame" "$OUT/noctalia.log" \
        && grep -qE "GPU usage source: unavailable|in \"layer:andromeda-panel\": Graphics" "$OUT/noctalia.log"
    }
    for page in appearance wallpaper desktop-dock lock-screen notifications launcher windows apps-tools power sound \
      keyboard-mouse accessibility wifi network phone-printers users-password privacy date-language updates-about bar:default; do
      "$NOCTALIA" msg settings-open "$page" > /dev/null
      seen "$page"
    done
    "$NOCTALIA" msg settings-close > /dev/null
    for panel in control-center launcher calendar notification-center clipboard stats display-mode; do
      "$NOCTALIA" msg panel-open "$panel" > /dev/null
      if [[ $panel == stats ]]; then
        # Its readings change all the time, so two pictures of it need never be the same.
        wait_for "the stats panel did not draw" stats_drew
        settle_shell
        grim "$OUT/panel-stats.png"
      else
        seen "panel-$panel"
      fi
      "$NOCTALIA" msg panel-close > /dev/null
      settle_shell
    done
    if [[ -n ${DESK_LAYOUT_STRICT:-} ]]; then
      "$NOCTALIA" msg panel-open shelf > /dev/null
      seen panel-shelf
      "$NOCTALIA" msg panel-close > /dev/null
    fi
  '
  sed -n "s/.*text size: \([0-9.]*\) in \"\([^\"]*\)\": /\1\t\2\t/p" "$OUT/noctalia.log" > "$OUT/sizes.tsv"
}
runs=()
for size in 1.0 1.1 1.5; do
  (OUT=$SHOWN/$size; RUNTIME=$RUNTIME/$size; mkdir -p "$OUT" "$RUNTIME"; one_run "$size") &
  runs+=($!)
done
for run in "${runs[@]}"; do wait "$run"; done
python3 -I - "$SHOWN/1.0/sizes.tsv" "$SHOWN/1.5/sizes.tsv" << 'PY'
import collections
import re
import sys


def sizes(path):
    out = collections.defaultdict(set)
    for line in open(path, encoding="utf-8"):
        size, surface, shown = line.rstrip("\n").split("\t", 2)
        # The minute may pass between the two runs.
        out[surface, re.sub(r"\b\d?\d:\d\d\b", "0:00", shown)].add(float(size))
    return out


small, large = sizes(sys.argv[1]), sizes(sys.argv[2])
both = sorted(small.keys() & large.keys())
fixed = [
    (key, small[key], large[key])
    for key in both
    if not (1.25 < min(large[key]) / min(small[key]) < 1.75 and 1.25 < max(large[key]) / max(small[key]) < 1.75)
]
for (surface, shown), before, after in fixed:
    print(f"{surface}: {shown!r} has size {sorted(before)} at 1 and {sorted(after)} at 1.5")
print(f"{len(both)} texts and symbols compared")
if len(both) < 200:
    sys.exit("FAIL: too few to compare: the pages did not open")
if fixed:
    sys.exit(f"FAIL: {len(fixed)} do not follow the interface size")
PY
echo "PASS; artifacts: $SHOWN"
