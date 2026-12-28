#!/usr/bin/env bash
# A drag that rests on an app brings its window up and goes on, so the file can be dropped inside the window
# (docs/design/rulebook/09a-components-chrome.md §9.4, held drag). Run for the dock on its own edge, there but hidden, in the
# panel, and for the Windows taskbar. Fails when:
#   - a minimized or covered window, or one on another workspace, does not come up, or a drop inside it does not arrive,
#   - with two windows their cards do not open, or resting on one does not bring that one up,
#   - an app that is not open does not start, or does not get the drop,
#   - a drag that only passes over an app brings it up.
# Shots for the eye go to $OUT.
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/drag-opens-app}
source "$(dirname "$0")/lib.sh"
POINTER=$ROOT/compositor/build-debug/tests/pointer-client

boot_headless 1
printf '\n[layout]\nmode = "floating"\n' >> "$RUNTIME/andromeda.toml"
run "$ANDROMEDA" msg config-reload > /dev/null
H=$RUNTIME/home
CONFIG=$H/.config/andromeda/shell/config.toml
mkdir -p "$H/.local/share/applications"
cat > "$RUNTIME/start-target.sh" <<START
#!/bin/sh
export DND_APP_ID=e2e.target GDK_BACKEND=wayland
echo \$\$ > "$RUNTIME/target.pid" # exec keeps it
exec python3 -I "$ROOT/tests/e2e/dnd_app.py" "\${1:-started}" /dev/null >> "\${LOG:-$OUT/target.log}" 2>&1
START
chmod +x "$RUNTIME/start-target.sh"
printf '[Desktop Entry]\nType=Application\nName=Target\nExec=%s started\nIcon=text-x-generic\n' "$RUNTIME/start-target.sh" \
  > "$H/.local/share/applications/e2e.target.desktop"
echo hello > "$H/file.txt"
cp "$CONFIG" "$RUNTIME/base.toml"
export ROOT POINTER H RUNTIME

cat > "$RUNTIME/checks.sh" <<'CHECKS'
fail() { echo "FAIL ($PLACE): $*"; [[ -z ${go:-} ]] || exec {go}>&-; exit 1; }
WAIT_S=8
tail -f /dev/null | "$POINTER" 1280 720 keyboard-only mod none hold > /dev/null &
window() { "$ANDROMEDA" windows --json | jq -ce --arg t "$1" '[.. | objects | select(.title? == $t)][0] // empty'; }
in_front() { window "$1" | jq -e '.active and (.minimized | not)' > /dev/null; }
behind() { ! in_front "$1"; }
gone() { ! window "$1" > /dev/null; }
# The middle of the app's icon on the screen.
icon() {
  local x y w h bx by
  case $PLACE in
    taskbar) echo "32 24" ;;
    panel)
      IFS=, read -r x y < <("$NOCTALIA" msg dock-apps | grep "^e2e.target|" | cut -d"|" -f4)
      read -r bx by < <("$ANDROMEDA" layers --json | jq -r '[.. | objects | select((.namespace? // "") | startswith("andromeda-bar"))][0] | "\(.x) \(.y)"')
      echo "$((x + bx)) $((y + by))" ;;
    *)
      read -r x y w h < <(grep "dock item e2e.target " "$OUT/noctalia.log" | tail -n 1 | awk '{print $(NF-3), $(NF-2), $(NF-1), $NF}')
      read -r bx by < <("$ANDROMEDA" layers --json | jq -r '[.[] | select(.namespace == "andromeda-dock")][0] | "\(.x) \(.y)"')
      echo "$((bx + x + w / 2)) $((by + y + h / 2))" ;;
  esac
}
has_icon() { [[ $(icon 2> /dev/null) =~ ^[0-9]+\ [0-9]+$ ]]; }
targets=()
open_target() { # title
  LOG=$OUT/$PLACE-$1.log "$RUNTIME/start-target.sh" "$1" & targets+=($!)
  wait_for "$1 did not open" in_front "$1"
}
close_targets() { for t in "${targets[@]}"; do kill "$t" 2> /dev/null || true; done; targets=(); }
open_source() {
  GDK_BACKEND=wayland python3 -I "$ROOT/tests/e2e/dnd_app.py" source "$H/file.txt" > "$OUT/$PLACE-source.log" 2>&1 & source=$!
  wait_for "the source did not open" in_front source
  # The dock makes room for the source, which moves the app.
  settle_shell; sleep 0.7
  read -r ix iy <<< "$(icon)"
  # A hidden dock keeps a strip at the edge, and a drag there shows it.
  onto=(); [[ $PLACE != hidden ]] || onto=(move "$ix" 719 pause 500)
  onto+=(move "$ix" "$iy")
}
# drag X Y...: takes the file from the source over the points. Each "hold" waits for next.
drag() {
  local w sx sy
  w=$(window source)
  sx=$(($(jq .x <<< "$w") + $(jq .w <<< "$w") / 4)); sy=$(($(jq .y <<< "$w") + $(jq .h <<< "$w") / 2))
  exec {go}> >(exec "$POINTER" 1280 720 move "$sx" "$sy" pause 200 press 272 move $((sx + 6)) $((sy + 6)) \
    move $((sx + 20)) $((sy + 20)) pause 100 "$@" release 272 pause 100 > /dev/null)
  pointer=$!
}
next() { echo >&"$go"; }
finish() { exec {go}>&-; go=; wait "$pointer" || fail "the pointer client failed"; }
dropped() { grep -qsx "dropped file://$H/file.txt" "$1"; }
# On the right half of the target, where the source lies over it until the target comes up.
drop=(800 360)
shot() { "$ANDROMEDA" settle > /dev/null; grim "$OUT/$PLACE-$1.png"; }

wait_for "the app has no icon" has_icon

# 1. Its one window, minimized.
open_target alone
"$ANDROMEDA" msg window-minimize > /dev/null
wait_for "the window did not minimize" behind alone
open_source
drag "${onto[@]}" hold move "${drop[@]}" pause 200 move $((drop[0] + 2)) "${drop[1]}" pause 200
wait_for "holding a file on the app did not bring its minimized window up" in_front alone
shot 1-held
next
finish
wait_for "the file did not arrive in the window" dropped "$OUT/$PLACE-alone.log"
kill "$source"; wait_for "the source stayed" gone source

# 2. On another workspace, and only passing over the app first.
"$ANDROMEDA" msg workspace-switch:2 > /dev/null
open_source
: > "$OUT/$PLACE-alone.log"
drag "${onto[@]}" pause 150 move 640 600 hold "${onto[@]}" hold move "${drop[@]}" pause 200 move $((drop[0] + 2)) "${drop[1]}" pause 200
sleep 1.5
behind alone || fail "passing over the app brought it up"
next
wait_for "holding a file on the app did not go to its window on another workspace" in_front alone
next
finish
wait_for "the file did not arrive in the window on the other workspace" dropped "$OUT/$PLACE-alone.log"
kill "$source"; wait_for "the source stayed" gone source

# 3. Two windows: their cards, and the one the drag rests on. The cards are 200 wide, 8 apart, 8 from the icon's edge.
open_target second
open_source
: > "$OUT/$PLACE-alone.log"
up() { [[ $PLACE == taskbar ]] && echo $((iy + 24 + 8 + 90)) || echo $((iy - $1)); }
if [[ $PLACE == taskbar ]]; then cards=(108 316); else cards=($((ix - 104)) $((ix + 104))); fi
rise=140; [[ $PLACE != panel ]] || rise=120
cy=$(up $rise)
drag "${onto[@]}" hold move "${cards[0]}" "$cy" hold move "${cards[1]}" "$cy" hold move "${drop[@]}" pause 200 move $((drop[0] + 2)) "${drop[1]}" pause 200
sleep 2
shot 3-cards
in_front source || fail "holding a file on an app with two windows brought one up without a choice"
next
one_up() { in_front alone || in_front second; }
wait_for "resting on a card did not bring its window up" one_up
shot 3-first
front=alone; in_front alone || front=second
next; sleep 0.2; next
finish
wait_for "the file did not arrive in the chosen window" dropped "$OUT/$PLACE-$front.log"
kill "$source"; wait_for "the source stayed" gone source
close_targets
wait_for "the windows stayed" gone alone
wait_for "the windows stayed" gone second

# 4. Not open: it starts.
rm -f "$OUT/target.log"
open_source
drag "${onto[@]}" hold move "${drop[@]}" pause 200 move $((drop[0] + 2)) "${drop[1]}" pause 200
sleep 0.7
gone started || fail "a closed app started too early"
wait_for "holding a file on a closed app did not start it" in_front started
settle_shell
shot 4-started
next
finish
wait_for "the file did not arrive in the app that started" dropped "$OUT/target.log"
kill "$source"; kill "$(< "$RUNTIME/target.pid")" || true
wait_for "the app stayed" gone started
CHECKS
export CHECKS=$RUNTIME/checks.sh DESK_DOCK_GEOMETRY=1 ANDROMEDA_LOG_LEVEL=debug

for PLACE in ${PLACES:-edge hidden panel taskbar}; do
  export PLACE
  cp "$RUNTIME/base.toml" "$CONFIG"
  printf '\n[weather]\nenabled = false\n' >> "$CONFIG"
  case $PLACE in
    taskbar) cat >> "$CONFIG" <<'CONFIG'
[bar.default]
position = "top"
islands = false
start = ["windows_taskbar"]
center = []
end = []
thickness = 48
margin_ends = 0
margin_edge = 0
padding = 12
[widget.windows_taskbar]
pinned = ["e2e.target"]
[dock]
enabled = false
CONFIG
      ;;
    panel) printf '[bar.default]\nposition = "bottom"\n[dock]\nenabled = true\nplace = "panel"\npinned = ["e2e.target"]\n' >> "$CONFIG" ;;
    *) printf '[dock]\nenabled = true\nplace = "edge"\nhide = "%s"\npinned = ["e2e.target"]\n' \
      "$([[ $PLACE == hidden ]] && echo always || echo never)" >> "$CONFIG" ;;
  esac
  with_noctalia 'source "$CHECKS"'
  echo "PASS $PLACE"
done
