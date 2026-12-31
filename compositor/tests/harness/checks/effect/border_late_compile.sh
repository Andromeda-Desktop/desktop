#!/usr/bin/env bash
# A border preset that a reload brings in while the render thread is busy compiles once the thread is done, and the
# window that was already open and at rest gets its ring without any further change.
set -euo pipefail

readonly IMAGE="$ANDROMEDA_RUNTIME_DIR/border-late.png"
cat > "$ANDROMEDA_RUNTIME_DIR/ring.glsl" <<'GLSL'
vec4 border(vec2 uv) { return vec4(1.0, 0.0, 0.0, 1.0); }
GLSL
cat >> "$ANDROMEDA_CONFIG" <<'EOF'

[animation]
enabled = false
[appearance]
border_width = 4
outer_border_width = 0
corner_radius = 0
[appearance.shadow]
enabled = false
[colors]
backdrop = "#000000FF"
[[window_rule]]
match.title = "^effect-late$"
default_floating = true
default_position = { x = 100, y = 100, anchor = "top_left" }
EOF
"$ANDROMEDA" msg config-reload > /dev/null

"$ANDROMEDA_UNMAP_CLIENT" effect-late 300 200 > "$ANDROMEDA_RUNTIME_DIR/effect-late.log" 2>&1 &
for _ in $(seq 80); do
  window=$("$ANDROMEDA" windows --json | jq -c '.[] | select(.title == "effect-late")')
  [[ -n $window ]] && break
  sleep 0.025
done
[[ -n $window ]] || { echo "the window never opened"; exit 1; }
"$ANDROMEDA" settle > /dev/null
read -r x y w < <(jq -r '"\(.x) \(.y) \(.w)"' <<< "$window")

"$ANDROMEDA" stall-submit 500 > /dev/null
cat >> "$ANDROMEDA_CONFIG" <<'EOF'
[effects]
border = "ring"
[effects.preset.ring]
kind = "border"
shader = "ring.glsl"
padding = 20
EOF
"$ANDROMEDA" msg config-reload > /dev/null
"$ANDROMEDA" settle > /dev/null
grim "$IMAGE"
# 12 px above the client lies inside the 20 px padding, which only the effect paints.
red=$("$ANDROMEDA_PIXEL_PROBE" "$IMAGE" count 'r > 0.9 && g < 0.1 && b < 0.1' "2x2+$((x + w / 2))+$((y - 12))")
if ((red < 4)); then
  echo "the window has no ring after a shader that had to wait compiled ($red of 4 pixels)"
  exit 1
fi
echo "a window at rest got the ring of a shader compiled after the render thread was busy"
