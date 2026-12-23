#!/usr/bin/env bash
# While the Deck's row glides, a card is baked again only when its desktop changed: windows with a title bar whose
# clients are idle keep the picture they have.
# harness: frame-log
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"

cat >> "$ANDROMEDA_CONFIG" <<'EOF'

[layout]
mode = "floating"

[output."HEADLESS-1"]
workspaces = 4

[overview]
style = "deck"
background_blur = false

[animation]
enabled = true
EOF
"$ANDROMEDA" msg config-reload > /dev/null
"$ANDROMEDA" settle > /dev/null

for n in 1 2 3 4; do
  "$ANDROMEDA" msg "workspace-switch:$n" > /dev/null
  FILL_COLOR=0xFF4040E0 "$ANDROMEDA_UNMAP_CLIENT" "still-$n" 700 450 > /dev/null 2>&1 &
  await_count "$n"
done
"$ANDROMEDA" msg workspace-switch:2 > /dev/null
"$ANDROMEDA" settle > /dev/null
"$ANDROMEDA" msg overview-open > /dev/null
"$ANDROMEDA" settle > /dev/null

now() { python3 -I -c 'import time; print(time.monotonic_ns())'; }

"$ANDROMEDA" clock-freeze > /dev/null
"$ANDROMEDA" msg workspace-switch:3 > /dev/null
# The step that changes desktop moves the highlight to another window, which bakes the cards of both.
for _ in 1 2 3; do "$ANDROMEDA" clock-advance 8 > /dev/null; done
start=$(now)
for _ in $(seq 10); do "$ANDROMEDA" clock-advance 8 > /dev/null; done
end=$(now)
"$ANDROMEDA" clock-resume > /dev/null
"$ANDROMEDA" settle > /dev/null
# The log trails the frames built by its ring depth.
"$ANDROMEDA" clock-freeze > /dev/null
for _ in $(seq 5); do "$ANDROMEDA" clock-advance 16 > /dev/null; done
"$ANDROMEDA" clock-resume > /dev/null

read -r frames bakes < <(awk -v a="$start" -v b="$end" '
  $2 == "HEADLESS-1" && $1 > a && $1 < b { n++; baked += $24 }
  END { print n + 0, baked + 0 }' "$ANDROMEDA_FRAME_LOG")
((frames >= 6)) || { echo "only $frames frames of the glide were logged"; exit 1; }
((bakes == 0)) || { echo "$bakes cards were baked again over $frames frames of a glide past idle windows"; exit 1; }
echo "$frames frames of a glide past idle windows baked no card"
