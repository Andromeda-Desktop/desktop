#!/usr/bin/env bash
# The Deck's blurred background is made once: making the pictures of its cards does not blur it again, so a second open
# and close draw no blur.
# harness: frame-log
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"

cat >> "$ANDROMEDA_CONFIG" <<'CONFIG'

[layout]
mode = "floating"

[output."HEADLESS-1"]
workspaces = 6

[overview]
style = "deck"

[animation]
enabled = true
CONFIG
"$ANDROMEDA" msg config-reload > /dev/null
"$ANDROMEDA_LAYER_CLIENT" HEADLESS-1 0 > /dev/null 2>&1 &
"$ANDROMEDA" settle > /dev/null
for n in 1 2 3 4 5 6; do
  "$ANDROMEDA" msg "workspace-switch:$n" > /dev/null
  FILL_COLOR=0xFF4040E0 "$ANDROMEDA_UNMAP_CLIENT" "kept-$n" 700 450 > /dev/null 2>&1 &
  await_count "$n"
done
"$ANDROMEDA" msg workspace-switch:3 > /dev/null
"$ANDROMEDA" settle > /dev/null

now() { python3 -I -c 'import time; print(time.monotonic_ns())'; }
open_close() {
  "$ANDROMEDA" clock-freeze > /dev/null
  "$ANDROMEDA" msg overview-open > /dev/null
  for _ in $(seq 32); do "$ANDROMEDA" clock-advance 16 > /dev/null; done
  "$ANDROMEDA" msg overview-close > /dev/null
  for _ in $(seq 32); do "$ANDROMEDA" clock-advance 16 > /dev/null; done
  "$ANDROMEDA" clock-resume > /dev/null
  "$ANDROMEDA" settle > /dev/null
}
open_close
start=$(now)
open_close
end=$(now)
# The log trails the frames built by its ring depth.
"$ANDROMEDA" clock-freeze > /dev/null
for _ in $(seq 5); do "$ANDROMEDA" clock-advance 16 > /dev/null; done
"$ANDROMEDA" clock-resume > /dev/null

read -r frames bakes blurs < <(awk -v a="$start" -v b="$end" '
  $2 == "HEADLESS-1" && $1 > a && $1 < b { n++; blurs += $5; bakes += $24 }
  END { print n + 0, bakes + 0, blurs + 0 }' "$ANDROMEDA_FRAME_LOG")
((frames >= 40 && bakes > 0)) || { echo "setup: $frames frames made $bakes card pictures"; exit 1; }
((blurs == 0)) || { echo "the unchanged background was blurred $blurs times over $frames frames of a second open"; exit 1; }
echo "$frames frames of a second open and close made $bakes card pictures and no blur"
