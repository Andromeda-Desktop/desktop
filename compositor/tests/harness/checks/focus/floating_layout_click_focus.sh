#!/usr/bin/env bash
# In the floating layout follows_mouse and follows_focus rest: a pointer crossing overlapping windows changes no focus
# and keyboard focus leaves the pointer in place, while a click still focuses. The *_floating keys turn each back on,
# and a tiling layout is not affected.
set -euo pipefail

source "$ANDROMEDA_HARNESS_LIB"

readonly POINTER="${ANDROMEDA_POINTER_CLIENT:-./build-debug/tests/pointer-client}"
readonly CLIENT="${ANDROMEDA_UNMAP_CLIENT:-./build-debug/tests/unmap-client}"
readonly BTN_LEFT=272

windows() { "$ANDROMEDA" windows --json; }
field() { windows | jq -r --arg title "$1" ".[] | select(.title == \$title) | .$2"; }
pointer() { "$POINTER" 1280 720 "$@" > /dev/null; "$ANDROMEDA" settle > /dev/null; }
configure() { # MODE FOLLOWS_MOUSE_FLOATING FOLLOWS_FOCUS_FLOATING
  cp "$base" "$ANDROMEDA_CONFIG"
  cat >> "$ANDROMEDA_CONFIG" << EOF

[animation]
enabled = false

[layout]
mode = "$1"

[input.focus]
follows_mouse = "always"
follows_mouse_floating = $2

[input.cursor]
follows_focus = true
follows_focus_floating = $3
EOF
  "$ANDROMEDA" msg config-reload > /dev/null
  "$ANDROMEDA" settle > /dev/null
}
stays_active() {
  [[ $(field "$1" active) == true ]] || { echo "$2: expected $1 to stay active: $(windows)"; exit 1; }
}

base="$ANDROMEDA_RUNTIME_DIR/click-focus-base.toml"
cp "$ANDROMEDA_CONFIG" "$base"
cat >> "$base" << 'EOF'

[[window_rule]]
match.title = "^click-left$"
default_position = { x = 100, y = 100, anchor = "top_left" }

[[window_rule]]
match.title = "^click-right$"
default_position = { x = 700, y = 100, anchor = "top_left" }
EOF

configure floating false false
for title in click-left click-right; do
  "$CLIENT" "$title" 400 300 > /dev/null 2>&1 &
  await_window "$title"
done
"$ANDROMEDA" settle > /dev/null
await_active click-right 'the window opened last'

pointer move 900 250
pointer move 300 250
stays_active click-right 'hover in the floating layout'
pointer move 300 250 click "$BTN_LEFT"
await_active click-left 'a click in the floating layout'

# The pointer rests on click-left: a keyboard focus that warped it would let the next hover land on click-right.
"$ANDROMEDA" msg "window-focus:$(field click-right id)" > /dev/null
"$ANDROMEDA" settle > /dev/null
await_active click-right 'keyboard focus in the floating layout'
configure floating true false
pointer move 301 250
await_active click-left 'hover with follows_mouse_floating'

configure dwindle false false
"$ANDROMEDA" settle > /dev/null
pointer move "$(($(field click-right x) + 40))" 300
await_active click-right 'hover in a tiling layout'
pointer move "$(($(field click-left x) + 40))" 300
await_active click-left 'hover back in a tiling layout'
