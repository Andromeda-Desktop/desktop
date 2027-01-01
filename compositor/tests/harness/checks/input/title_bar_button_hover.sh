#!/usr/bin/env bash
# harness: xcursor-theme=true
# Real title bar buttons select the pointing cursor and visibly contrast with light and dark backgrounds.
set -euo pipefail
source "$(dirname "$ANDROMEDA_HARNESS_LIB")/title_bar.sh"

# Give the named pointing cursor a distinct size so the renderer can identify it without a host theme dependency.
python3 - "$XCURSOR_PATH" "$XCURSOR_THEME" <<'PY'
from pathlib import Path
import shutil, struct, sys
root = Path(sys.argv[1])
target = root / 'ssd-buttons' / 'cursors'
target.mkdir(parents=True)
shutil.copyfile(root / sys.argv[2] / 'cursors/default', target / 'default')
chunks, tocs, offset = [], [], 40
for size, width in [(24, 7), (48, 14)]:
    chunk = struct.pack('<9I', 36, 0xFFFD0002, size, 1, width, width, 0, 0, 0)
    chunk += struct.pack('<I', 0xFF00FF00) * width * width
    tocs.append(struct.pack('<3I', 0xFFFD0002, size, offset))
    chunks.append(chunk)
    offset += len(chunk)
(target / 'pointer').write_bytes(struct.pack('<4I', 0x72756358, 16, 0x00010000, 2) + b''.join(tocs + chunks))
PY
sed -i 's/^theme = .*/theme = "ssd-buttons"/' "$ANDROMEDA_CONFIG"
cat >>"$ANDROMEDA_CONFIG" <<'EOF'
[animation]
enabled = false
[appearance]
ui_scale = 1.0
border_width = 0
outer_border_width = 0
corner_radius = 0
[appearance.shadow]
enabled = false
[appearance.title_bar]
mode = "forced"
height = 28
button_position = "right"
[colors.title_bar]
background = "#000000FF"
background_unfocused = "#000000FF"
[input.focus]
follows_mouse = false
[output.HEADLESS-1]
scale = 1
[[window_rule]]
match.title = "^button-hover-"
default_floating_size_px = { width = 300, height = 160 }
default_position = { x = 50, y = 70, anchor = "top_left" }
EOF
"$ANDROMEDA" msg config-reload >/dev/null
image=$ANDROMEDA_RUNTIME_DIR/button-hover.png

cursor_at() {
  local x=$1 y=$2 size=$3 label=$4 state
  "$ANDROMEDA_POINTER_CLIENT" "$output_w" "$output_h" move "$x" "$y"
  grim -l 0 -c "$image"
  state=$("$ANDROMEDA" cursor-state --json)
  jq -e --argjson size "$((size * scale))" '.image.texture_width == $size and .image.texture_height == $size' \
    <<<"$state" >/dev/null || {
    echo "$label: wrong rendered cursor: $state"
    exit 1
  }
}
# The summed channels of a button's wash at `$1`, 8 px above its centre and clear of its mark.
wash() {
  # One logical pixel; its top left image pixel is the one at the point, at any scale.
  grim -l 0 -g "$1,$((button_y - 8)) 1x1" "$image"
  "$ANDROMEDA_PIXEL_PROBE" "$image" pixel 0 0 | awk '{print $1 + $2 + $3}'
}

for scale in 1 2; do
  sed -i "s/^scale = .*/scale = $scale/" "$ANDROMEDA_CONFIG"
  "$ANDROMEDA" msg config-reload >/dev/null
  read -r output_w output_h < <("$ANDROMEDA" outputs --json | jq -r '.[0].logical_size | "\(.width) \(.height)"')
  for layout in scrolling floating; do
    "$ANDROMEDA" msg "workspace-set-layout:$layout" >/dev/null
    for side in right left; do
      sed -i "s/^button_position = .*/button_position = \"$side\"/" "$ANDROMEDA_CONFIG"
      "$ANDROMEDA" msg config-reload >/dev/null
      for kind in normal fixed; do
        title=button-hover-$kind
        if [[ $kind == fixed ]]; then
          FIXED_SIZE=1 "$ANDROMEDA_SUBSURFACE_CLIENT" "$title" 300 160 >"$ANDROMEDA_RUNTIME_DIR/$title.log" 2>&1 &
        else
          "$ANDROMEDA_UNMAP_CLIENT" "$title" 300 160 >"$ANDROMEDA_RUNTIME_DIR/$title.log" 2>&1 &
        fi
        client=$!
        title_bar_wait_field "$title" title_bar true
        "$ANDROMEDA" settle >/dev/null
        read -r x y w < <(title_bar_window "$title" | jq -r '"\(.x) \(.y) \(.w)"')
        empty_x=$((x + w / 2))
        button_y=$((y - 14))
        close_x=$((x + w - 24)) maximize_x=$((x + w - 56))
        if [[ $side == left ]]; then
          close_x=$((x + 24)) maximize_x=$((x + 56))
        fi
        cursor_at "$empty_x" "$button_y" 3 "empty title bar"
        normal=$(wash "$close_x")
        cursor_at "$close_x" "$button_y" 7 "close button"
        hovered=$(wash "$close_x")
        ((hovered > normal + 30)) || {
          echo "dark title bar hover showed no wash: $normal to $hovered"
          exit 1
        }
        cursor_at "$maximize_x" "$button_y" "$([[ $kind == fixed ]] && echo 3 || echo 7)" "$kind maximize"
        if [[ $kind == normal ]]; then
          cursor_at "$maximize_x" "$button_y" 7 "maximize before a press"
          hovered=$(wash "$maximize_x")
          pointer_hold "$output_w" "$output_h" press 272 -- move "$empty_x" "$button_y" release 272
          pressed=$(wash "$maximize_x")
          ((pressed != hovered)) || {
            echo "pressed button was indistinguishable from hover"
            exit 1
          }
          pointer_release
        fi
        cursor_at "$empty_x" "$button_y" 3 "leaving the buttons"

        # The wash shows on a light bar too.
        sed -i 's/#000000FF/#FFFFFFFF/g' "$ANDROMEDA_CONFIG"
        "$ANDROMEDA" msg config-reload >/dev/null
        normal=$(wash "$close_x")
        cursor_at "$close_x" "$button_y" 7 "close button on a light bar"
        hovered=$(wash "$close_x")
        ((hovered < normal - 30)) || {
          echo "light title bar hover showed no wash: $normal to $hovered"
          exit 1
        }
        cursor_at "$empty_x" "$button_y" 3 "cancelled button press"
        title_bar_wait_field "$title" title_bar true
        sed -i 's/#FFFFFFFF/#000000FF/g' "$ANDROMEDA_CONFIG"
        "$ANDROMEDA" msg config-reload >/dev/null
        kill "$client"
        wait "$client" 2>/dev/null || true
        title_bar_wait_absent "$title"
      done
    done
  done
done
echo "title bar buttons show pointing cursors, stronger hover colors, and distinct pressed feedback"
