#!/usr/bin/env bash
# While a window animates to a new size, every surface of it is drawn scaled to the presented box. A desynchronized
# subsurface that commits on its own mid-animation (a themed backdrop that animates, a video) must keep that scale: its
# commit reset the buffer to its natural size, so a window shrinking from maximized showed its parent, or the wallpaper
# behind a translucent one, past the child's new width until the window's own next commit. The client's parent is red
# under a blue child that covers it, so any red on screen is the parent showing past the child. When the animation ends
# the child, which last committed the size it rests at, has to lose that scale too.
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"

readonly LOG="$ANDROMEDA_RUNTIME_DIR/subsurface-size-animation.log"
readonly CONTROL="$ANDROMEDA_RUNTIME_DIR/subsurface-size-animation.fifo"
readonly BLUE='b > 0.5 && r < 0.3 && g < 0.3'
readonly RED='r > 0.5 && b < 0.3 && g < 0.3'

cat >> "$ANDROMEDA_CONFIG" <<'EOF'

[animation]
duration_ms = 2000
curve = "linear"

[appearance]
border_width = 0
outer_border_width = 0
corner_radius = 0

[appearance.shadow]
enabled = false

[layout.scrolling]
default_extent_fraction = 0.5
EOF
"$ANDROMEDA" msg config-reload > /dev/null

mkfifo "$CONTROL"
exec {control_fd}<> "$CONTROL"
CHILD_ON_STDIN=1 "$ANDROMEDA_SUBSURFACE_CLIENT" subsurface-size-animation 600 400 < "$CONTROL" > "$LOG" 2>&1 &
await_lines "$LOG" mapped 1
"$ANDROMEDA" settle > /dev/null

bbox() {
  grim "$ANDROMEDA_RUNTIME_DIR/$1.png"
  "$ANDROMEDA_PIXEL_PROBE" "$ANDROMEDA_RUNTIME_DIR/$1.png" bbox "$2"
}

"$ANDROMEDA" msg window-toggle-maximize > /dev/null
"$ANDROMEDA" settle > /dev/null
read -r _ _ maximized_w _ < <(bbox maximized "$BLUE")

# Halfway through the shrink the client has already drawn at its new size, so its buffers are scaled up to the
# presented box. The child then commits once on its own.
"$ANDROMEDA" clock-freeze > /dev/null
"$ANDROMEDA" msg window-toggle-maximize > /dev/null
"$ANDROMEDA" clock-advance 1000 > /dev/null
printf 'c' >&"$control_fd"
await_lines "$LOG" child-committed 1
read -r _ _ during_w _ < <(bbox during "$BLUE")
read -r red_x _ red_w _ < <("$ANDROMEDA_PIXEL_PROBE" "$ANDROMEDA_RUNTIME_DIR/during.png" bbox "$RED")
"$ANDROMEDA" clock-advance 3000 > /dev/null
"$ANDROMEDA" clock-resume > /dev/null
"$ANDROMEDA" settle > /dev/null
read -r _ _ resting_w _ < <(bbox resting "$BLUE")

read -r window_w < <("$ANDROMEDA" windows --json | jq -r '.[] | select(.title == "subsurface-size-animation") | .w')
if ((resting_w != window_w)); then
  echo "the child kept its animated crop after the resize: $resting_w px wide in a window of $window_w"
  exit 1
fi
if ((resting_w == 0 || maximized_w - resting_w < 300)); then
  echo "setup: unmaximize did not shrink the window: maximized=$maximized_w resting=$resting_w"
  exit 1
fi
if ((red_w > 0)); then
  echo "the child's own commit dropped its animated scale: the parent showed ${red_w} px wide from x=$red_x"
  echo "  blue was $during_w px wide mid-animation, between maximized=$maximized_w and resting=$resting_w"
  exit 1
fi
if ((during_w <= resting_w + 50 || during_w >= maximized_w - 50)); then
  echo "setup: the sample was not mid-animation: maximized=$maximized_w during=$during_w resting=$resting_w"
  exit 1
fi
echo "the child kept the presented scale through its own commit: $maximized_w -> $during_w -> $resting_w"
