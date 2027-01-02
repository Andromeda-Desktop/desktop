#!/usr/bin/env bash
# The eye of Show Desktop moves on its own (shell/src/shell/bar/widgets/bar_eye_mind.h): in the left corner of the bar,
# in its middle and in its right corner it looks at the pointer on the bar and at a notification from where it stands,
# never off the screen, shuts its eyes beside a password box, and takes a click at once in the middle of a mood, at the
# corner of the screen too. With `moves` off it rests in its smile whatever happens. The moods that wait for minutes are
# in shell/tests/bar_eye_mind_test.cpp.
# Pictures go to $OUT (default ./artifacts/bar-eye-moods).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/bar-eye-moods}
source "$(dirname "$0")/lib.sh"
UNMAP=$ROOT/compositor/build-debug/tests/unmap-client
POINTER=$ROOT/compositor/build-debug/tests/pointer-client
export EYE_READ=$ROOT/tests/e2e/bar_eye_read.py
ASKPASS=${ASKPASS:-$(dirname "$NOCTALIA")/andromeda-askpass}

# bar_config START CENTER END MOVES: a bar in one piece along the top.
bar_config() {
  cat << CONFIG
[weather]
enabled = false

[accessibility]
ui_scale = 1.0

[bar.default]
position = "top"
islands = false
start = [$1]
center = [$2]
end = [$3]
thickness = 32
margin_ends = 0
margin_edge = 0
padding = 0
radius_top_left = 0
radius_top_right = 0
radius_bottom_left = 0
radius_bottom_right = 0

[widget.show_desktop]
moves = $4

[dock]
enabled = false
CONFIG
}
CONFIG=$RUNTIME/home/.config/andromeda/shell/config.toml
boot_headless 1
printf '\n[layout]\nmode = "floating"\n' >> "$RUNTIME/andromeda.toml"
run "$ANDROMEDA" msg config-reload > /dev/null
cp "$CONFIG" "$RUNTIME/base.toml"
bar_config '"show_desktop"' '' '"clock"' true > "$RUNTIME/left.toml"
bar_config '"clock"' '"show_desktop"' '' true > "$RUNTIME/middle.toml"
# As in the Mac bar: room at the ends, and more of it at the right one, which is the button's up to the screen's edge.
bar_config '"clock"' '' '"show_desktop"' true | sed 's/^padding = 0$/padding = 12\npadding_end = 24/' > "$RUNTIME/right.toml"
bar_config '"clock"' '"show_desktop"' '' false > "$RUNTIME/off.toml"
cat "$RUNTIME/base.toml" "$RUNTIME/left.toml" > "$CONFIG"

with_noctalia '
  fail() { echo "FAIL: $place: $*" >&2; exit 1; }
  pointer() { "'"$POINTER"'" 1280 720 "$@" > /dev/null; }
  # eye FILTER: a jq filter holds for the eye as it shows now.
  eye() {
    grim -g "0,0 1280x32" "$OUT/now.png"
    seen=$(python3 -I "$EYE_READ" "$OUT/now.png")
    [[ -n $seen ]] && jq -e "$1" <<< "$seen" > /dev/null
  }
  keep() { cp "$OUT/now.png" "$OUT/$place-$1.png"; }
  rests() { eye ".face == \"smile\" and .look[0] == 0"; }
  minimized_is() { [[ $("$ANDROMEDA" windows --json | jq -r ".[] | select(.title == \"desk-a\") | .minimized") == "$1" ]]; }
  look() { # ahead|left|right|down: where it looks
    case $1 in
      ahead) eye ".face == \"open\" and (.look | map(fabs) | max) < 1" ;;
      left) eye ".face == \"open\" and .look[0] <= -1" ;;
      right) eye ".face == \"open\" and .look[0] >= 1" ;;
      down) eye ".face == \"open\" and .look[1] >= 1 and (.look[0] | fabs) <= 2" ;;
    esac
  }
  place=start
  APP_ID=desk-a FILL_COLOR=0xFF3060C0 "'"$UNMAP"'" desk-a 600 400 > "$OUT/client.log" 2>&1 &
  WAIT_S=5 wait_for "the window did not map" minimized_is false

  # moods WHERE X NOTICE: the eye stands at X; NOTICE is where it looks for a notification in the top right corner.
  moods() {
    place=$1
    cat "$RUNTIME/base.toml" "$RUNTIME/$place.toml" > "'"$CONFIG"'"
    pointer move 640 500
    settle_shell
    there() { eye "(.x - $2) | fabs < 3"; }
    WAIT_S=8 wait_for "the eye is not at $2: ${seen:-no eye}" there "$@"
    WAIT_S=8 wait_for "it does not rest in its smile" rests
    keep rest
    if (($2 < 1000)); then
      pointer move 1100 16
      WAIT_S=2 wait_for "it does not look at a pointer on its right" look right
      keep pointer-right
    fi
    if (($2 > 300)); then
      pointer move 200 16
      WAIT_S=2 wait_for "it does not look at a pointer on its left" look left
      keep pointer-left
    fi
    pointer move 640 500
    WAIT_S=2 wait_for "it goes on looking after the pointer has left the bar" rests
    id=$(notify-send -p -a Messages -c im.received "Hello" "It comes in the corner")
    WAIT_S=2 wait_for "it does not look at a notification: ${seen:-}" look "$3"
    keep notice
    # The click counts in the middle of that look, at the very corner for an eye that stands in one.
    corner=$(($2 < 100 ? 0 : $2 > 1180 ? 1279 : $2))
    pointer move "$corner" 0 click 272
    WAIT_S=3 wait_for "a click at $corner,0 did not minimize the window" minimized_is true
    WAIT_S=6 wait_for "it does not open ahead under the pointer: ${seen:-}" look ahead
    keep click
    pointer move "$corner" 0 click 272
    WAIT_S=3 wait_for "a second click did not bring it back" minimized_is false
    gdbus call --session -d org.freedesktop.Notifications -o /org/freedesktop/Notifications \
      -m org.freedesktop.Notifications.CloseNotification "$id" > /dev/null
    pointer move 640 500
    WAIT_S=5 wait_for "it does not come to rest after a click" rests
  }
  moods left 26 right
  moods middle 640 right
  moods right 1242 down

  # The shell takes a question only from sudo, through the helper as it is installed: with its own group.
  if [[ -g "'"$ASKPASS"'" ]] && command -v sudo > /dev/null; then
    SUDO_ASKPASS="'"$ASKPASS"'" sudo -k -A true > /dev/null 2>&1 &
    asked=$!
    shut() { eye ".face == \"shut\""; }
    WAIT_S=5 wait_for "its eyes are not shut beside a password box" shut
    keep password
    pkill -P "$asked"
    WAIT_S=5 wait_for "its eyes stay shut after the password box is gone" rests
  else
    echo "not checked: the password box (sudo and its installed helper are not here)"
  fi

  place=off
  cat "$RUNTIME/base.toml" "$RUNTIME/off.toml" > "'"$CONFIG"'"
  settle_shell
  there() { eye "(.x - 640) | fabs < 3"; }
  WAIT_S=8 wait_for "the eye is not in the middle" there
  pointer move 1100 16
  notify-send -a Messages -c im.received "Hello" "It comes in the corner"
  for _ in {1..8}; do
    rests || fail "it moves although that is turned off: $seen"
    sleep 0.1
  done
  pointer move 640 16
  opens() { eye ".face == \"open\""; }
  WAIT_S=2 wait_for "it does not open under the pointer" opens
'
echo "PASS; artifacts: $OUT"
