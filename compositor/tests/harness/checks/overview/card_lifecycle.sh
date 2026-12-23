#!/usr/bin/env bash
# A card admitted while the overview is open follows the same reveal as a normal-mode opener: a tile that takes space from
# its neighbour slides in with it on windows_move, opaque from its first frame, and a window that takes nobody's space
# fades in on windows_in. Closing a card during tiled reflow must discard the copied windows_move effect before
# windows_out runs. The move shader paints the live blue card red and the cyan one yellow. The close shader then paints
# its snapshot green only when it samples the original blue client, or magenta when the stale move shader is still
# composed into the snapshot.
set -euo pipefail

readonly FIRST_LOG="$ANDROMEDA_RUNTIME_DIR/overview-close-first.log"
readonly SECOND_LOG="$ANDROMEDA_RUNTIME_DIR/overview-close-second.log"
readonly MOVING="$ANDROMEDA_RUNTIME_DIR/overview-close-moving.png"
readonly DURING="$ANDROMEDA_RUNTIME_DIR/overview-close-during.png"
readonly OPENED="$ANDROMEDA_RUNTIME_DIR/overview-close-opened.png"
readonly AFTER="$ANDROMEDA_RUNTIME_DIR/overview-close-after.png"
readonly LANDED="$ANDROMEDA_RUNTIME_DIR/overview-close-landed.png"
readonly FLOAT_LOG="$ANDROMEDA_RUNTIME_DIR/overview-close-float.log"
readonly FADING="$ANDROMEDA_RUNTIME_DIR/overview-close-fading.png"
readonly FADED="$ANDROMEDA_RUNTIME_DIR/overview-close-faded.png"

cat > "$ANDROMEDA_RUNTIME_DIR/overview-move.glsl" <<'GLSL'
vec4 animation(vec2 uv) {
    vec4 source = andromeda_sample(uv);
    return vec4(source.a, step(0.5, source.g), 0.0, source.a);
}
GLSL
cat > "$ANDROMEDA_RUNTIME_DIR/overview-close.glsl" <<'GLSL'
vec4 animation(vec2 uv) {
    vec4 source = andromeda_sample(uv);
    return source.b > 0.5 ? vec4(0.0, 1.0, 0.0, 1.0) : vec4(1.0, 0.0, 1.0, 1.0);
}
GLSL

cat >> "$ANDROMEDA_CONFIG" <<'EOF'

[layout]
mode = "master"

[animation]
curve = "linear"

[animation.windows_in]
enabled = true
duration_ms = 600
style = "fade"

[effects.preset.windows_out_overview_close]
kind = "animation"
shader = "overview-close.glsl"
[animation.windows_out]
enabled = true
duration_ms = 1000
effect = "windows_out_overview_close"

[effects.preset.windows_move_overview_move]
kind = "animation"
shader = "overview-move.glsl"
[animation.windows_move]
enabled = true
duration_ms = 1600
effect = "windows_move_overview_move"

[colors]
backdrop = "#000000FF"

[colors.overview]
background_tint = "#000000FF"
workspace_background = "#000000FF"

[appearance]
border_width = 0
outer_border_width = 0
corner_radius = 0

[appearance.shadow]
enabled = false

[overview]
style = "strip"
zoom = 0.5

[[window_rule]]
match.title = "^overview-close-float$"
default_floating = true
default_floating_size_px = { width = 420, height = 260 }
default_position = { x = 430, y = 230, anchor = "top_left" }
EOF
"$ANDROMEDA" msg config-reload > /dev/null

color_pixels() {
  local image=$1 expression=$2
  "$ANDROMEDA_PIXEL_PROBE" "$image" count "$expression"
}

FILL_COLOR=0xFF0000FF "$ANDROMEDA_UNMAP_CLIENT" overview-close-first 1200 700 > "$FIRST_LOG" 2>&1 &
for _ in $(seq 80); do
  first=$("$ANDROMEDA" windows --json | jq -c '.[] | select(.title == "overview-close-first")')
  [[ -n $first ]] && break
  sleep 0.025
done
if [[ -z ${first:-} ]]; then
  echo "first overview close client never mapped"
  exit 1
fi
first_id=$(jq -r .id <<< "$first")
"$ANDROMEDA" settle

"$ANDROMEDA" msg overview-open > /dev/null
"$ANDROMEDA" settle

# Animation time only moves by clock-advance from here: samples land 120 ms and 720 ms into the admission, and 120 ms
# into the close. Advancing 1600 ms finishes every timeline of the admission. The tile that grows after the close first
# waits up to 150 ms for its client to redraw, so 1800 ms finish that reflow.
"$ANDROMEDA" clock-freeze

# Mapping the second tile starts a long windows_move transition on the established first tile and its overview card.
FILL_COLOR=0xFF00FFFF "$ANDROMEDA_UNMAP_CLIENT" overview-close-second 1200 700 > "$SECOND_LOG" 2>&1 &
for _ in $(seq 80); do
  if [[ $("$ANDROMEDA" windows --json | jq length) -eq 2 ]]; then
    break
  fi
  sleep 0.025
done
if [[ $("$ANDROMEDA" windows --json | jq length) -ne 2 ]]; then
  echo "second overview close client never mapped"
  exit 1
fi
"$ANDROMEDA" clock-advance 120
grim "$MOVING"
moving_red=$(color_pixels "$MOVING" 'r > 0.8 && g < 0.1 && b < 0.1')
if ((moving_red < 4000)); then
  echo "setup did not put the first overview card under windows_move: red_pixels=$moving_red"
  exit 1
fi

# The opener slides in alongside the reflow its admission caused, exactly as it would outside the overview. A fade on
# windows_in would leave it at a fifth of its strength here.
readonly OPENER_MOVES='r > 0.8 && g > 0.8 && b < 0.1'
moving_opener=$(color_pixels "$MOVING" "$OPENER_MOVES")
if ((moving_opener < 4000)); then
  echo "the overview opener did not slide in, opaque, alongside the neighbour reflow: opaque=$moving_opener"
  exit 1
fi

"$ANDROMEDA" clock-advance 600
grim "$OPENED"
opened_red=$(color_pixels "$OPENED" 'r > 0.8 && g < 0.1 && b < 0.1')
opened_opener=$(color_pixels "$OPENED" "$OPENER_MOVES")
if ((opened_red < 4000 || opened_opener < 4 * moving_opener)); then
  echo "the overview opener did not grow with the neighbour reflow: red=$opened_red opener=$moving_opener then $opened_opener"
  exit 1
fi
"$ANDROMEDA" clock-advance 1600
"$ANDROMEDA" settle
grim "$LANDED"
landed_cyan=$(color_pixels "$LANDED" 'g > 0.8 && b > 0.8 && r < 0.1')
landed_moving=$(color_pixels "$LANDED" 'r > 0.8 && b < 0.1')
if ((landed_cyan <= opened_opener || landed_moving > 40)); then
  echo "the overview opener did not land in its slot without windows_move: opaque=$landed_cyan moving=$landed_moving"
  exit 1
fi

"$ANDROMEDA" msg "window-close:$first_id" > /dev/null
for _ in $(seq 80); do
  grep -q '^unmapped$' "$FIRST_LOG" && break
  sleep 0.01
done
if ! grep -q '^unmapped$' "$FIRST_LOG"; then
  echo "overview close client never unmapped: $(cat "$FIRST_LOG")"
  exit 1
fi
"$ANDROMEDA" clock-advance 120
grim "$DURING"
during_green=$(color_pixels "$DURING" 'g > 0.8 && r < 0.1 && b < 0.1')
during_magenta=$(color_pixels "$DURING" 'r > 0.8 && g < 0.1 && b > 0.8')
if ((during_green < 4000)); then
  echo "overview card did not run windows_out from its original client buffer: green=$during_green magenta=$during_magenta"
  exit 1
fi
if ((during_magenta > 40)); then
  echo "overview close snapshot retained its stale windows_move shader: green=$during_green magenta=$during_magenta"
  exit 1
fi

"$ANDROMEDA" clock-advance 1800
"$ANDROMEDA" settle
grim "$AFTER"
after_green=$(color_pixels "$AFTER" 'g > 0.8 && r < 0.1 && b < 0.1')
after_magenta=$(color_pixels "$AFTER" 'r > 0.8 && g < 0.1 && b > 0.8')
if ((after_green > 40 || after_magenta > 40)); then
  echo "overview close snapshot remained after windows_out: green=$after_green magenta=$after_magenta"
  exit 1
fi

# A floating opener takes nobody's space, so windows_in fades it in where it stands and ends after 600 ms.
FILL_COLOR=0xFFFFFF00 "$ANDROMEDA_UNMAP_CLIENT" overview-close-float 420 260 > "$FLOAT_LOG" 2>&1 &
for _ in $(seq 80); do
  [[ $("$ANDROMEDA" windows --json | jq length) -eq 2 ]] && break
  sleep 0.025
done
if [[ $("$ANDROMEDA" windows --json | jq length) -ne 2 ]]; then
  echo "floating overview client never mapped"
  exit 1
fi
readonly FLOAT_OPAQUE='r > 0.8 && g > 0.8 && b < 0.1'
"$ANDROMEDA" clock-advance 120
grim "$FADING"
# Over the cyan tile a yellow window at a fifth of its strength keeps green full and takes a little blue away.
fading=$(color_pixels "$FADING" 'r > 0.1 && r < 0.7 && g > 0.8 && b > 0.3 && b < 0.95')
early=$(color_pixels "$FADING" "$FLOAT_OPAQUE")
if ((fading < 4000 || early > 40)); then
  echo "the floating overview opener did not fade in on windows_in: dim=$fading opaque=$early"
  exit 1
fi
"$ANDROMEDA" clock-advance 600
grim "$FADED"
faded=$(color_pixels "$FADED" "$FLOAT_OPAQUE")
if ((faded < 4000)); then
  echo "the floating overview opener never finished its windows_in: opaque=$faded"
  exit 1
fi

echo "overview openers slid in with their reflow or faded in, and the close discarded windows_move and cleaned up"
