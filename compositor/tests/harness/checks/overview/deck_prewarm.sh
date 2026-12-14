#!/usr/bin/env bash
# While the Deck's row glides, the card that enters the view next on the side it travels toward is baked before it
# appears; a settled deck bakes nothing ahead.
# harness: frame-log
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"

cat >> "$ANDROMEDA_CONFIG" <<'EOF'

[layout]
mode = "floating"

[output."HEADLESS-1"]
workspaces = 10

[overview]
style = "deck"
background_blur = false

[animation]
enabled = true
EOF
"$ANDROMEDA" msg config-reload > /dev/null
"$ANDROMEDA" settle > /dev/null

# Only desktop 4 holds a window, the first card beyond the three in view (desktops 1 to 3): a card with a window is
# baked again on every pass of a glide, so its bakes tell the prewarmed card from the ones in view, which are empty.
readonly BLUE='r < 0.4 && g < 0.4 && b > 0.7'
readonly SHOT="$ANDROMEDA_RUNTIME_DIR/deck-prewarm.png"
"$ANDROMEDA" msg workspace-switch:4 > /dev/null
FILL_COLOR=0xFF4040E0 "$ANDROMEDA_UNMAP_CLIENT" prewarm-fourth 700 450 > /dev/null 2>&1 &
await_count 1
"$ANDROMEDA" msg workspace-switch:1 > /dev/null
"$ANDROMEDA" settle > /dev/null
"$ANDROMEDA" msg overview-open > /dev/null
"$ANDROMEDA" settle > /dev/null

# The log trails the frames built by its ring depth, so frames are advanced until the work of the ones that matter is
# written. Work done outside a frame build counts on the last frame that started before it.
idle_frames() {
  "$ANDROMEDA" clock-freeze > /dev/null
  for _ in $(seq 5); do "$ANDROMEDA" clock-advance 16 > /dev/null; done
  "$ANDROMEDA" clock-resume > /dev/null
}
bakes_since() {
  awk -v t0="$1" '
    $2 == "HEADLESS-1" { start[++n] = $1; baked[n] = $24 }
    END {
      first = 1
      for (i = 1; i <= n; i++) if (start[i] <= t0) first = i
      for (i = first; i <= n; i++) total += baked[i]
      print total + 0
    }' "$ANDROMEDA_FRAME_LOG"
}
now() { python3 -I -c 'import time; print(time.monotonic_ns())'; }

idle_frames
t_idle=$(now)
idle_frames
idle=$(bakes_since "$t_idle")
((idle == 0)) || { echo "a settled deck baked $idle cards"; exit 1; }

# The glide stays frozen between frames, so desktop 4 is still beyond the view when the log is read.
"$ANDROMEDA" clock-freeze > /dev/null
t_glide=$(now)
"$ANDROMEDA" msg workspace-switch:2 > /dev/null
for _ in $(seq 12); do "$ANDROMEDA" clock-advance 8 > /dev/null; done
grim -o HEADLESS-1 "$SHOT"
entered=$("$ANDROMEDA_PIXEL_PROBE" "$SHOT" count "$BLUE")
baked=$(bakes_since "$t_glide")
"$ANDROMEDA" clock-resume > /dev/null
((entered == 0)) || { echo "desktop 4 was already in view when the glide was read: $entered blue pixels"; exit 1; }
((baked >= 4)) || { echo "the glide toward desktop 4 rendered $baked bakes before it entered the view, too few for the card beyond it"; exit 1; }

"$ANDROMEDA" settle > /dev/null
idle_frames
t_rest=$(now)
idle_frames
rest=$(bakes_since "$t_rest")
((rest == 0)) || { echo "the deck baked $rest cards after the glide settled"; exit 1; }
echo "a glide baked the card beyond the view $baked times before it showed; settled decks bake none"
