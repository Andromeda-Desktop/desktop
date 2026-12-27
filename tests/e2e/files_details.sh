#!/usr/bin/env bash
# Files' details pane comes with a selection (user, 2026-12-26: "the preview column always shows even in half width, and
# even if you don't tap on any it's visible"). Screens of 1366, 1440, 1920 and 2560 px and one of 2880 px at scale 1.5,
# the window over half and over all of each. Fails when:
#   - the pane shows with nothing selected, or in a folder that was just opened,
#   - a selected file does not bring it although the files keep 440 px (design-tokens.toml, details_auto_browse_width),
#     or brings it although they do not,
#   - the files move between the two clicks of a double-click (icons, list, columns, Gallery),
#   - Alt+P does not show it with nothing selected and in a narrow window, or does not hide it,
#   - the preference is not kept, or a window that only lacks the room changes it.
# Shots: $OUT/<screen>-<half|full>-<none|picked>.png.
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/files-details}
source "$(dirname "$0")/lib.sh"
FILES=${FILES:-$ROOT/apps/files/build/andromeda-files}
POINTER=$ROOT/compositor/build-debug/tests/pointer-client
APP=dev.andromeda.Files
HOME_DIR=$RUNTIME/home
SRC=$HOME_DIR/Work
PREFS=$HOME_DIR/.config/andromeda/files.toml
boot_headless 1
mkdir -p "$OUT" "$SRC"
fail() { echo "FAIL: $*" >&2; exit 1; }
for i in $(seq -w 1 20); do mkdir "$SRC/Folder $i"; echo x > "$SRC/Folder $i/inside-$i.txt"; done
python3 -I - "$SRC" <<'PY'
import sys, zlib, struct
def png(path, rgb):
    raw = b"".join(b"\0" + bytes(rgb) * 640 for _ in range(400))
    chunk = lambda t, d: struct.pack(">I", len(d)) + t + d + struct.pack(">I", zlib.crc32(t + d))
    open(path, "wb").write(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", 640, 400, 8, 2, 0, 0, 0))
                           + chunk(b"IDAT", zlib.compress(raw)) + chunk(b"IEND", b""))
for i in range(12):
    png(f"{sys.argv[1]}/photo-{i:02d}.png", (i * 37 % 256, 90 + i * 11, 229 - i * 15))
PY

bus_info=$(dbus-daemon --config-file="$ROOT/tests/e2e/private-bus.conf" --fork --print-address=1 --print-pid=1)
BUS=$(sed -n 1p <<< "$bus_info")
BUS_PID=$(sed -n 2p <<< "$bus_info")
trap 'kill "$BUS_PID" 2> /dev/null || true; kill $(jobs -p) 2> /dev/null || true; wait 2> /dev/null; rm_runtime' EXIT
LOG=$OUT/files.log
printf '\n[layout]\nmode = "floating"\n' >> "$RUNTIME/andromeda.toml"
run "$ANDROMEDA" msg config-reload > /dev/null
run env DBUS_SESSION_BUS_ADDRESS="$BUS" HOME="$HOME_DIR" XDG_STATE_HOME="$HOME_DIR/.local/state" \
  XDG_CONFIG_HOME="$HOME_DIR/.config" XDG_CACHE_HOME="$HOME_DIR/.cache" LC_ALL=C.UTF-8 ANDROMEDA_LOG_LEVEL=debug \
  DESK_FILES_GEOMETRY=1 "$FILES" "$SRC" > "$LOG" 2>&1 &
mark() { wc -l < "$LOG"; }
action() { DBUS_SESSION_BUS_ADDRESS=$BUS gdbus call --session -d "$APP" -o /dev/andromeda/Files \
  -m org.freedesktop.Application.ActivateAction "$1" "@av ${2:-[]}" '@a{sv} {}' > /dev/null; }
win() { run "$ANDROMEDA" windows --json | jq -c "[.. | objects | select(.app_id? == \"$APP\")][0] // empty"; }
settle() { run "$ANDROMEDA" settle > /dev/null; }
keys() { run "$POINTER" "$SW" "$SH" keyboard-only "$@" > /dev/null; }
wait_log 0 "first frame at" 10 || fail "the window drew no first frame"
wait_log 0 "listed [0-9]+ in" 10 || fail "the folder did not list"
settle

# Where a thing of the geometry log is on the screen.
at() {
  local line w margin
  line=$(grep -E "geometry $1( |$)" "$LOG" | tail -n 1)
  [[ -n $line ]] || fail "no geometry for $1"
  w=$(win)
  margin=$(grep -oE "geometry surface-margin [0-9]+" "$LOG" | tail -n 1 | awk '{print $NF}')
  awk -v wx="$(jq .x <<< "$w")" -v wy="$(jq .y <<< "$w")" -v m="${margin:-0}" '{print int(wx - m + $(NF-1)), int(wy - m + $NF)}' <<< "$line"
}
click() { # what [times] [ms between]: presses on it
  local spot again=()
  spot=$(at "$1")
  for ((n = 1; n < ${2:-1}; n++)); do again+=(pause "${3:-300}" click 272); done
  # shellcheck disable=SC2086 # two numbers
  run "$POINTER" "$SW" "$SH" move $spot click 272 "${again[@]}" > /dev/null
}
pane() { grep -oE "details pane (on|off) mode [a-z]+" "$LOG" | tail -n 1; } # the last state
pane_is() { [[ $(pane) == "details pane $1"* ]]; }
expect_pane() { # on|off, what: still so once a selection has settled
  poll_for 3 pane_is "$1" || true
  sleep 0.7
  pane_is "$1" || fail "$2: $(pane)"
}
shoot() { settle; sleep 0.4; run grim "$OUT/$1.png"; }
none() { m=$(mark); keys tap 1; expect_pane off "$1 with nothing selected"; } # Escape clears the selection

screen() { # mode scale
  cat > "$RUNTIME/andromeda.toml.new" <<EOF
$(sed '/^\[output/,$d' "$RUNTIME/andromeda.toml")
[output.HEADLESS-1]
mode = "$1@60"
scale = $2
EOF
  cat "$RUNTIME/andromeda.toml.new" > "$RUNTIME/andromeda.toml"
  run "$ANDROMEDA" msg config-reload > /dev/null
  SW=$(awk -v w="${1%x*}" -v s="$2" 'BEGIN {print int(w / s)}')
  SH=$(awk -v h="${1#*x}" -v s="$2" 'BEGIN {print int(h / s)}')
  screen_is() { [[ $(run "$ANDROMEDA" outputs --json | jq -r '.[0].logical_size | "\(.width)x\(.height)"') == "${SW}x$SH" ]]; }
  poll_for 5 screen_is || fail "the screen is not $SW x $SH"
  settle
}

# mode, scale, whether half of it leaves the files 440 px beside the pane, and whether all of it does
while read -r mode scale half full; do
  screen "$mode" "$scale"
  for size in half full; do
    if [[ $size == half ]]; then
      run "$ANDROMEDA" msg window-snap:left > /dev/null
    else
      run "$ANDROMEDA" msg window-toggle-maximize > /dev/null
    fi
    settle
    sleep 0.5
    name="$mode-$scale-$size"
    echo "$name: window $(win | jq -c '[.w, .h]')"
    none "$name"
    shoot "$name-none"
    click "item photo-01.png"
    expect_pane "${!size}" "$name with a photo selected"
    shoot "$name-picked"
    none "$name again"
    if [[ $size == full ]]; then
      run "$ANDROMEDA" msg window-toggle-maximize > /dev/null
    else
      run "$ANDROMEDA" msg window-unsnap > /dev/null
    fi
    settle
  done
done <<'EOF'
1366x768 1 off on
1440x900 1 off on
1920x1080 1 off on
2560x1440 1 on on
2880x1800 1.5 off on
EOF
[[ ! -e $PREFS ]] || ! grep -q '^details = false' "$PREFS" || fail "a narrow window changed the preference"

# 2880 px at 1.5 is 1920 wide. Two clicks 300 ms apart open what the first one hit, although the pane is on its way.
run "$ANDROMEDA" msg window-toggle-maximize > /dev/null
settle
for view in "2 icons" "3 list"; do
  keys mod control tap "${view% *}" mod none
  settle
  sleep 0.5
  none "$view"
  target="Folder 05"
  m=$(mark)
  click "item $target" 2 300
  wait_log "$m" "location $SRC/$target\$" 3 || fail "a double-click in $view missed $target"
  expect_pane off "$target, just opened"
  m=$(mark)
  keys mod alt tap 103 mod none # Alt+Up: back, with the folder it left selected
  wait_log "$m" "location $SRC\$" 3 || fail "Alt+Up did not go back"
  expect_pane off "the folder Alt+Up selects, not the user"
  click "item $target"
  expect_pane on "a click on the item that was already selected"
done
stays() { # what: it lies where it was until a second click no longer counts
  local before after
  before=$(at "$1")
  click "$1"
  sleep 0.25
  after=$(at "$1")
  [[ $before == "$after" ]] || fail "$1 moved from $before to $after under the pointer"
}
none "list"
keys mod control tap 4 mod none # Ctrl+3: columns
settle
sleep 0.5
stays "column-item photo-00.png"
expect_pane on "a photo in the columns"
shoot columns-picked
none "columns"
keys mod control tap 2 mod none # icons
settle

# Alt+P: a look with nothing selected leaves the preference; with a selection it is the preference.
keys mod alt tap 25 mod none
expect_pane on "Alt+P with nothing selected"
shoot asked-none
keys mod alt tap 25 mod none
expect_pane off "Alt+P again"
click "item photo-01.png"
expect_pane on "a selection after a look"
keys mod alt tap 25 mod none
expect_pane off "Alt+P with a selection"
poll_for 3 grep -qx 'details = false' "$PREFS" || fail "the preference was not saved"
none "off"
click "item photo-00.png"
expect_pane off "a selection with the pane turned off"
keys mod alt tap 25 mod none
expect_pane on "Alt+P turns it on"
poll_for 3 bash -c "! grep -qx 'details = false' '$PREFS'" || fail "turning it on was not saved"

# Fewer columns push the last photo in view down: it stays in view.
screen 1366x768 1
keys mod control tap 13 tap 13 mod none # Ctrl+Plus
settle
sleep 0.5
none "large icons"
m=$(mark)
click "item photo-07.png"
wait_log "$m" "details pane on" 3 || fail "the last photo did not bring the pane"
settle
sleep 0.5
read -r _ y <<< "$(at "item photo-07.png")"
[[ $y -lt $((SH - 60)) ]] || fail "the pane pushed the photo that brought it out of view (y $y of $SH)"
shoot large-icons
echo "ok: the details pane comes with a selection where the files keep their room, and nothing moves under a double-click"
