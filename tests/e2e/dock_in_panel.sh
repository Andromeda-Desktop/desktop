#!/usr/bin/env bash
# The dock as a pill in the panel (docs/design/rulebook/09a-components-chrome.md §9.4), run twice: a panel at the bottom,
# which takes the dock by itself, and one at the top, which takes it when asked. Fails when:
#   - the pill is not in the panel, or a dock stands beside it, or an app moves while others open, close or change workspace, or while
#     a workspace is added or goes away,
#   - an app says the wrong thing: in use, open here, open on another workspace, closed, or the launcher takes the lens from the
#     app in use,
#   - the menu of the app in use does not open, or a right click on an app that is not in front does not offer File, Edit
#     and the rest, or a pick there does not reach the app and bring it to the front,
#   - many apps reach the pills beside the clock, on a wide or a small screen, instead of waiting behind "+N", or "+N" does
#     not say that the app in use is behind it, or the card it opens does not bring that app to the front,
#   - a file dropped on an app does not open with it, or one dropped on the Trash does not go there,
#   - choosing an edge of its own does not bring the dock back there and the app name back into the panel.
# Shots for the eye go to $OUT.
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/dock-in-panel}
source "$(dirname "$0")/lib.sh"
POINTER=$ROOT/compositor/build-debug/tests/pointer-client
UNMAP=$ROOT/compositor/build-debug/tests/unmap-client
FILEOPS=${FILEOPS:-$ROOT/system/target/debug/andromeda-fileops}

boot_headless 1
printf '\n[layout]\nmode = "floating"\n' >> "$RUNTIME/andromeda.toml"
run "$ANDROMEDA" msg config-reload > /dev/null
H=$RUNTIME/home
CONFIG=$H/.config/andromeda/shell/config.toml
mkdir -p "$H/.local/share/applications" "$H/.local/share/Trash/files" "$H/.local/share/Trash/info"
cat > "$H/.local/share/applications/dropcatch.desktop" <<DESKTOP
[Desktop Entry]
Type=Application
Name=Drop Catch
Exec=sh -c 'for f; do echo "\$f"; done >> $OUT/caught.txt' sh %F
Icon=text-x-generic
MimeType=text/plain;
DESKTOP
printf '\n[accessibility]\nui_scale = 1.0\n' >> "$CONFIG"
cp "$CONFIG" "$RUNTIME/base.toml"
export ROOT POINTER UNMAP FILEOPS H

cat > "$RUNTIME/checks.sh" <<'CHECKS'
fail() { echo "FAIL ($EDGE): $*"; "$NOCTALIA" msg dock-apps; exit 1; }
WAIT_S=8
tail -f /dev/null | "$POINTER" 1280 720 keyboard-only mod none hold > /dev/null &
"$FILEOPS" > "$OUT/fileops-$EDGE.log" 2>&1 &
wait_for "the FileOps1 daemon is not on the bus" gdbus introspect --session -d org.andromeda.FileOps1 -o /org/andromeda/FileOps1
apps() { "$NOCTALIA" msg dock-apps | cut -d"|" -f1,2 | paste -sd, -; }
apps_are() { [[ $(apps) == "$1" ]]; }
expect() { poll_for 10 apps_are "$1" || fail "$2: wanted $1, got $(apps)"; }
# The compositor draws its first frames in software here, and one can take longer than the message waits for an answer.
layers() {
  local all try
  for try in 1 2 3 4 5; do
    if all=$("$ANDROMEDA" layers --json); then echo "$all"; return; fi
  done
  fail "the compositor does not say its layers" >&2
}
# The middle of a place on the screen: the message tells it within the panel's surface.
at() {
  local x y bx by
  IFS=, read -r x y < <("$NOCTALIA" msg dock-apps | grep "^$1|" | cut -d"|" -f4)
  read -r bx by < <(layers | jq -r '[.. | objects | select((.namespace? // "") | startswith("andromeda-bar"))][0] | "\(.x) \(.y)"')
  echo "$((x + bx)) $((y + by))"
}
windows=()
open() { APP_ID=$1 FILL_COLOR=0xFF3060C0 "$UNMAP" "$1" 300 200 > /dev/null 2>&1 & windows+=($!); }
docks() { layers | jq '[.[] | select(.namespace == "andromeda-dock" and .w > 0)] | length'; }
ptr() { "$POINTER" 1280 720 "$@" > /dev/null; }
# The button goes up once the place under the pointer has taken the offer, as a hand does when it sees the place light up.
drag() { # x0 y0 x1 y1 log-of-the-app
  local go pointer log=$5
  exec {go}> >(exec "$POINTER" 1280 720 move "$1" "$2" pause 300 press 272 move $(($1 + 6)) $(($2 + 6)) \
    move $(($1 + 20)) $(($2 + 20)) move "$3" "$4" pause 200 move $(($3 + 1)) "$4" hold release 272 > /dev/null)
  pointer=$!
  offer_taken() { [[ $(grep "^action " "$log" | tail -n 1) == "action "[1-9]* ]]; }
  wait_for "the place at $3 $4 does not take the file" offer_taken
  echo >&"$go"
  exec {go}>&-
  wait "$pointer"
}
shot() { settle_shell; stable_grim "$OUT/$EDGE-$1.png"; }

# 1. The pill, and no dock beside it.
expect "dropcatch|closed,trash|empty" "an idle pill"
[[ $(docks) == 0 ]] || fail "a dock stands beside the panel"
read -r x y <<< "$(at dropcatch)"
if [[ $EDGE == top ]]; then (( y < 48 )) || fail "the pill is not at the top ($y)"; else (( y > 672 )) || fail "the pill is not at the bottom ($y)"; fi

# 2. What an app says. The first ones keep their places all along.
open win-a
expect "dropcatch|closed,win-a|active,trash|empty" "one window"
first=$(at win-a)
open win-b
expect "dropcatch|closed,win-a|open,win-b|active,trash|empty" "two windows"
[[ $(at win-a) == "$first" ]] || fail "win-a moved from $first to $(at win-a) when another app opened"
"$ANDROMEDA" msg workspace-switch:2 > /dev/null
open win-c
expect "dropcatch|closed,win-a|elsewhere,win-b|elsewhere,win-c|active,trash|empty" "another workspace"
shot marks
[[ $(at win-a) == "$first" ]] || fail "win-a moved from $first to $(at win-a) when a workspace got its dot"
"$ANDROMEDA" msg workspace-switch:1 > /dev/null
expect_front() { [[ $("$ANDROMEDA" windows --json | jq -r '.[] | select(.active) | .title') == "$1" ]]; }
read -r ax ay <<< "$(at win-a)"
ptr move "$ax" "$ay" pause 200 click 272
poll_for 5 expect_front win-a || fail "a press on an app did not bring it to the front"
expect "dropcatch|closed,win-a|active,win-b|open,win-c|elsewhere,trash|empty" "a press on an app"
[[ $(at win-a) == "$first" ]] || fail "win-a moved from $first to $(at win-a)"

# The pointer rests on it: its icon is larger, and no place has moved for that.
shot hover
[[ $(at win-a) == "$first" ]] || fail "win-a moved from $first to $(at win-a) under the pointer"

# The launcher takes the keyboard. The user has not left the app, so the lens stays on it.
open_launcher
settle_shell
apps_are "dropcatch|closed,win-a|active,win-b|open,win-c|elsewhere,trash|empty" || fail "the launcher took the lens from the app in use: $(apps)"
"$NOCTALIA" msg panel-close > /dev/null
poll_for 5 expect_front win-a || fail "win-a did not come back once the launcher closed"

# The app in use still has its menu, though the pill draws no arrow for it.
GDK_BACKEND=wayland python3 -I "$ROOT/tests/e2e/menu_app.py" Notes > "$OUT/menu-$EDGE.log" 2>&1 &
menu_app=$!
poll_for 10 expect_front Notes || fail "the app with menus did not come up"
settle_shell
open_menu() { [[ $("$NOCTALIA" msg app-menu) == ok ]]; }
wait_for "the menu of the app in use did not open" open_menu
shot app-menu
wtype -k Right
stable_grim "$OUT/$EDGE-app-menu-file.png"
wtype -k Return
activated() { grep -q "^activated new-window$" "$OUT/menu-$EDGE.log"; }
wait_for "the first action of the menu did not reach the app" activated

# Not in front, it offers the same menus on a right click, before the dock's own rows.
ptr move "$ax" "$ay" pause 200 click 272
poll_for 5 expect_front win-a || fail "win-a did not come back to the front"
notes=$("$NOCTALIA" msg dock-apps | cut -d"|" -f1 | grep -i menutest)
read -r nx ny <<< "$(at "$notes")"
ptr move "$nx" "$ny" pause 300 click 273
shot right-click
wtype -k Down
wtype -k Right
stable_grim "$OUT/$EDGE-right-click-file.png"
wtype -k Return
twice() { [[ $(grep -c "^activated new-window$" "$OUT/menu-$EDGE.log") == 2 ]]; }
wait_for "the first action of the right-click menu did not reach the app" twice
poll_for 5 expect_front Notes || fail "a pick in the right-click menu did not bring the app to the front"
ptr move 640 360 pause 100
kill "$menu_app"
expect "dropcatch|closed,win-a|active,win-b|open,win-c|elsewhere,trash|empty" "the app with menus closed"

# 3. More apps than there is room for: the pill ends before the pills beside the clock, and the rest wait.
for n in 1 2 3 4 5 6 7 8 9; do
  open "more-$n"
  opened() { "$ANDROMEDA" windows --json | jq -e --arg t "more-$n" 'any(.[]; .title == $t)' > /dev/null; }
  wait_for "more-$n did not map" opened
done
# The shell hears of a window after the compositor maps it, so this counts to all thirteen apps, shown and hidden.
behind() { "$NOCTALIA" msg dock-apps | awk -F"|" '/^[+]/ {n += $1; active = $2 == "active"; next} $1 != "trash" {n++} END {exit !(active && n == 13)}'; }
poll_for 10 behind || fail "\"+N\" does not hold the rest of thirteen apps, the one in use among them"
more=$("$NOCTALIA" msg dock-apps | grep "^+")
hidden=$(cut -d"|" -f1 <<< "$more" | tr -d +)
read -r mx my <<< "$(at "+$hidden")"
# The place is 32 wide, the pill ends 5 after it, and the room before the clock starts at 392 at the latest with three
# numbers in the stats. A computer without a temperature sensor has two: then the longer pill after the clock sets the
# room, the same on both sides, and it starts at 407.
numbers=$("$NOCTALIA" msg stats | awk -F'|' '{print NF}')
beside=$(( numbers >= 3 ? 392 : 407 ))
(( mx + 16 + 5 <= beside - 8 )) || fail "the pill reaches the pills beside the clock ($mx)"
[[ $(at win-a) == "$first" ]] || fail "win-a moved when the pill filled up"
shot many

# On a small screen one value of the stats is left, from 356, and only the symbol of the pill after the clock.
grep -q "^\[output.HEADLESS-1\]" "$RUNTIME/andromeda.toml" || printf '\n[output.HEADLESS-1]\nmode = "1280x720@60"\n' >> "$RUNTIME/andromeda.toml"
sed -i "s/^mode = \"1280x720@60\"/mode = \"1024x768@60\"/" "$RUNTIME/andromeda.toml"
"$ANDROMEDA" msg config-reload > /dev/null
moved() { read -r nx ny <<< "$(at trash)"; (( nx $1 1000 )); }
wait_for "the panel did not follow the small screen" moved "<"
settle_shell
read -r nx ny <<< "$(at "$("$NOCTALIA" msg dock-apps | grep "^+" | cut -d"|" -f1)")"
(( nx + 16 + 5 <= 356 - 8 )) || fail "the pill reaches the stats on a small screen ($nx)"
shot small
sed -i "s/^mode = \"1024x768@60\"/mode = \"1280x720@60\"/" "$RUNTIME/andromeda.toml"
"$ANDROMEDA" msg config-reload > /dev/null
wait_for "the panel did not follow the wide screen" moved ">"
poll_for 10 behind || fail "the hidden apps did not come back on the wide screen"

# 4. The card of the hidden apps: five to a row, over a panel at the bottom and under one at the top. The last is the app
# in use; another one comes to the front when pressed.
ptr move "$mx" "$my" pause 200 click 272
sleep 1
grim "$OUT/$EDGE-more.png"
columns=$(( hidden < 5 ? hidden : 5 )); rows=$(( (hidden + columns - 1) / columns ))
cx=$(( mx - columns * 36 + 36 )); (( cx < 60 )) && cx=60
if [[ $EDGE == top ]]; then cy=$(( my + 16 + 8 + 8 + 40 )); else cy=$(( my - 16 - 8 - 8 - rows * 80 + 40 )); fi
ptr move "$cx" "$cy" pause 300 click 272
front=more-$(( 10 - hidden ))
poll_for 5 expect_front "$front" || fail "the card did not bring $front to the front"
ptr move 640 360 pause 100

# 5. Files. The windows would cover the source, so they close first; what closed leaves the pill.
kill "${windows[@]}" 2> /dev/null || true
expect "dropcatch|closed,trash|empty" "every window closed"
echo one > "$H/$EDGE-one.txt"; echo two > "$H/$EDGE-two.txt"
for name in one two; do
  GDK_BACKEND=wayland python3 -I "$ROOT/tests/e2e/dnd_app.py" "dnd-$name" "$H/$EDGE-$name.txt" > "$OUT/dnd-$EDGE-$name.log" 2>&1 &
  source=$!
  source_window() { "$ANDROMEDA" windows --json | jq -ce "[.. | objects | select(.title? == \"dnd-$name\")][0] // empty"; }
  wait_for "the GTK app did not map" source_window
  settle_shell
  w=$(source_window)
  sx=$(( $(jq .x <<< "$w") + $(jq .w <<< "$w") / 4 )); sy=$(( $(jq .y <<< "$w") + $(jq .h <<< "$w") / 2 ))
  if [[ $name == one ]]; then
    read -r tx ty <<< "$(at dropcatch)"
    drag "$sx" "$sy" "$tx" "$ty" "$OUT/dnd-$EDGE-$name.log"
    caught() { grep -qsx "$H/$EDGE-one.txt" "$OUT/caught.txt"; }
    wait_for "the app did not open the file dropped on it" caught
  else
    read -r tx ty <<< "$(at trash)"
    drag "$sx" "$sy" "$tx" "$ty" "$OUT/dnd-$EDGE-$name.log"
    trashed() { [[ ! -e $H/$EDGE-two.txt && -e $H/.local/share/Trash/files/$EDGE-two.txt ]]; }
    wait_for "the file dropped on the Trash is not in it" trashed
    full() { [[ $(apps) == *"trash|full" ]]; }
    wait_for "the Trash does not show that it holds something" full
  fi
  kill "$source" 2> /dev/null || true
done
rm -f "$H/.local/share/Trash/files/"* "$H/.local/share/Trash/info/"*

# 6. An edge of its own: the dock is back there, and the panel has the app name again.
sed -i "s/^place = .*/place = \"edge\"/" "$H/.config/andromeda/shell/config.toml"
own_edge() { [[ $("$NOCTALIA" msg dock-apps) == none && $(docks) == 1 ]]; }
wait_for "the dock did not go back to its own edge" own_edge
shot edge
CHECKS
export CHECKS=$RUNTIME/checks.sh

rm -f "$OUT/caught.txt"
for EDGE in bottom top; do
  export EDGE
  place=auto; [[ $EDGE == top ]] && place=panel
  cp "$RUNTIME/base.toml" "$CONFIG"
  # Places are measured, so the interface is drawn at 1.0 and not at the 1.1 it starts with.
  printf '\n[bar.default]\nposition = "%s"\n\n[weather]\nenabled = false\n\n[desktop_icons]\nenabled = true\n\n[dock]\nenabled = true\nplace = "%s"\npinned = ["dropcatch"]\n\n[accessibility]\nui_scale = 1.0\n' \
    "$EDGE" "$place" >> "$CONFIG"
  with_noctalia 'source "$CHECKS"'
  echo "PASS a panel at the $EDGE"
done
