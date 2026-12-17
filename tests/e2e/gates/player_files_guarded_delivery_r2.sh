#!/usr/bin/env bash
# Acceptance gate for the native Files Open path, deliberately outside the
# default E2E glob until the installed Player supports confirmed placement.
# Invoke once per cell: player|external x enter|double-click.
set -euo pipefail
if [[ $# != 2 || ! $1 =~ ^(player|external|cold|cancel)$ || ! $2 =~ ^(enter|double-click)$ ]]; then
  echo "usage: $0 {player|external|cold|cancel} {enter|double-click}" >&2
  exit 2
fi
handler=$1
gesture=$2
OUT=${OUT:-$(pwd)/artifacts/files-player-workspace/$handler-$gesture}
source "$(dirname "$0")/../lib.sh"
FILES=${FILES:-$ROOT/apps/files/build/andromeda-files}
PLAYER=${PLAYER:-$ROOT/apps/player/build/andromeda-player}
POINTER=${ANDROMEDA_POINTER_CLIENT:-$ROOT/compositor/build-debug/tests/pointer-client}
APP=dev.andromeda.Player
FILES_APP=dev.andromeda.Files
HOME_DIR=$RUNTIME/home
OPEN_DIR=$HOME_DIR/from-files
OLD=$HOME_DIR/original.mkv
QUEUE=$HOME_DIR/original-next.mkv
NEW=$OPEN_DIR/fresh.mkv
SECOND=$OPEN_DIR/later.mkv
RECEIPT=$RUNTIME/external-opens
unset NESTED_PARENT AUTOSTART SLEEP_ON_TEST_BUS
mkdir -p "$OUT" "$RUNTIME/bin"
if [[ $handler == cold ]]; then
  # The stock private test bus deliberately has no service directories. Stage
  # only Player's actual packaged service template, never host services.
  mkdir -p "$RUNTIME/cold-services"
  sed "s|@bindir@|$RUNTIME/bin|g" "$ROOT/apps/player/data/$APP.service.in" > "$RUNTIME/cold-services/$APP.service"
  {
    printf '#!/usr/bin/env bash\nset -euo pipefail\nunset DISPLAY XDG_CONFIG_HOME XDG_DATA_HOME XDG_STATE_HOME XDG_CACHE_HOME\n'
    printf 'export HOME=%q XDG_RUNTIME_DIR=%q WAYLAND_DISPLAY=wayland-0 ANDROMEDA_SOCKET=%q ANDROMEDA_LOG_LEVEL=debug\n' \
      "$HOME_DIR" "$RUNTIME" "$RUNTIME/andromeda-wayland-0.sock"
    printf 'export DBUS_SESSION_BUS_ADDRESS=$(<%q)\nexport DBUS_SYSTEM_BUS_ADDRESS="$DBUS_SESSION_BUS_ADDRESS"\n' "$RUNTIME/bus.address"
    printf 'printf "cold service exec\\n" > %q\n' "$OUT/player-service-receipt"
    printf 'exec %q "$@" > %q 2>&1\n' "$(realpath "$PLAYER")" "$OUT/player.log"
  } > "$RUNTIME/bin/andromeda-player"
  chmod +x "$RUNTIME/bin/andromeda-player"
  sed "s|</busconfig>|  <servicedir>$RUNTIME/cold-services</servicedir>\n</busconfig>|" \
    "$ROOT/tests/e2e/private-bus.conf" > "$RUNTIME/cold-bus.conf"
  # Scope the config override to the one helper boot; the config remains a
  # private, per-case copy of the stock harness bus.
  dbus-daemon() {
    if [[ ${1:-} == "--config-file=$ROOT/tests/e2e/private-bus.conf" ]]; then
      shift
      exec dbus-daemon --config-file="$RUNTIME/cold-bus.conf" "$@"
    else
      exec dbus-daemon "$@"
    fi
  }
else
  ln -s "$(realpath "$PLAYER")" "$RUNTIME/bin/andromeda-player"
fi
boot_headless 1
if [[ $handler == cold ]]; then unset -f dbus-daemon; fi
run "$ANDROMEDA" log-level debug > /dev/null
cat >> "$RUNTIME/andromeda.toml" <<'CONFIG'
[output.HEADLESS-1]
workspaces = 3
CONFIG
run "$ANDROMEDA" msg config-reload > /dev/null

win() { run "$ANDROMEDA" windows --json; }
spaces() { run "$ANDROMEDA" workspaces --json; }
active_space() { spaces | jq -r '.[] | select(.active) | .id'; }
player_set() { win | jq -c --arg app "$APP" '[.[] | select(.app_id == $app)]'; }
only_window() { win | jq -ce --arg app "$1" '[.[] | select(.app_id == $app)] | first // empty'; }
property() {
  run env DBUS_SESSION_BUS_ADDRESS="$BUS_ADDRESS" gdbus call --session --timeout 2 -d org.mpris.MediaPlayer2.andromeda.Player \
    -o /org/mpris/MediaPlayer2 -m org.freedesktop.DBus.Properties.Get org.mpris.MediaPlayer2.Player "$1" 2>/dev/null
}
track() { property Metadata | grep -Fq -- "$1"; }
status() { property PlaybackStatus | grep -Fq -- "'$1'"; }
has_queue() { property CanGoNext | grep -Fq true; }
position() { property Position | sed -En 's/^\(<int64 ([0-9]+)>,\)$/\1/p'; }
same_bus_owner() { [[ $(owner) == "$original_owner" ]]; }
owner() {
  run env DBUS_SESSION_BUS_ADDRESS="$BUS_ADDRESS" gdbus call --session --timeout 2 \
    -d org.freedesktop.DBus -o /org/freedesktop/DBus -m org.freedesktop.DBus.GetNameOwner "$APP"
}
fail() {
  printf 'FAIL: %s\n' "$*" >&2
  win | tee "$OUT/failure-windows.json" >&2 || true
  spaces | tee "$OUT/failure-workspaces.json" >&2 || true
  tail -n 50 "$OUT/player.log" >&2 || true
  tail -n 50 "$OUT/files.log" >&2 || true
  exit 1
}
mkdir -p "$OPEN_DIR" "$HOME_DIR/.local/share/applications"
export PATH="$RUNTIME/bin:$PATH"
export LC_ALL=C.UTF-8
install -m 644 "$ROOT/apps/player/data/$APP.desktop" "$HOME_DIR/.local/share/applications/"
# The installed Player remains running even when a different app is the default.
# The external recorder receives the file via %f; it neither opens a window nor
# delegates to Player. All associations and receipts live in the temporary HOME.
desktop="$APP.desktop"
if [[ $handler == external ]]; then
  desktop=org.example.FilesOpenProbe.desktop
  cat >"$RUNTIME/bin/external-open" <<'HANDLER'
#!/usr/bin/env bash
set -eu
[[ $# == 2 ]]
printf '%s\n' "$2" >> "$1"
HANDLER
  chmod +x "$RUNTIME/bin/external-open"
  cat >"$HOME_DIR/.local/share/applications/$desktop" <<ENTRY
[Desktop Entry]
Type=Application
Name=Files Open probe
Exec="$RUNTIME/bin/external-open" "$RECEIPT" %f
MimeType=video/x-matroska;
Terminal=false
ENTRY
fi
printf '[Default Applications]\nvideo/x-matroska=%s;\n[Added Associations]\nvideo/x-matroska=%s;\n' \
  "$desktop" "$desktop" > "$HOME_DIR/.config/mimeapps.list"
run gio mime video/x-matroska > "$OUT/mime-default.txt"
grep -Fxq "Default application for “video/x-matroska”: $desktop" "$OUT/mime-default.txt" ||
  fail "unexpected MIME default before opening Files"
ffmpeg -hide_banner -loglevel error -nostdin -f lavfi -i color=c=0x133d62:size=320x240:rate=12 \
  -f lavfi -i sine=frequency=440 -t 60 -c:v libx264 -preset ultrafast -c:a aac "$OLD"
ln "$OLD" "$QUEUE"
if [[ $handler == cancel ]]; then
  printf 'not a video' > "$NEW"
else
  ln "$OLD" "$NEW"
fi
ln "$OLD" "$SECOND"
if [[ $handler != cold ]]; then
spawn env DBUS_SESSION_BUS_ADDRESS="$BUS_ADDRESS" ANDROMEDA_LOG_LEVEL=debug "$PLAYER" "$OLD" "$QUEUE" \
  > "$OUT/player.log" 2>&1
poll_for 15 only_window "$APP" > /dev/null || fail "original Player did not map"
poll_for 15 track /original.mkv || fail "original track not loaded"
poll_for 10 status Playing || fail "original session not playing"
poll_for 5 has_queue || fail "original queue missing"
original=$(only_window "$APP")
original_id=$(jq -r .id <<< "$original")
original_space=$(jq -r .workspace <<< "$original")
original_owner=$(owner)
else
  original_space=$(active_space)
  ! owner > /dev/null 2>&1 || fail "cold fixture unexpectedly started Player before the Files gesture"
  activatables=$(run env DBUS_SESSION_BUS_ADDRESS="$BUS_ADDRESS" gdbus call --session --timeout 2 \
    -d org.freedesktop.DBus -o /org/freedesktop/DBus -m org.freedesktop.DBus.ListActivatableNames)
  grep -Fq "'$APP'" <<< "$activatables" || fail "packaged Player service is missing from the private bus"
fi

run "$ANDROMEDA" msg workspace-switch:2 > /dev/null
run "$ANDROMEDA" settle > /dev/null
files_space=$(active_space)
[[ -n $files_space && $files_space != "$original_space" ]] || fail "second workspace did not open"
spawn env DBUS_SESSION_BUS_ADDRESS="$BUS_ADDRESS" ANDROMEDA_LOG_LEVEL=debug DESK_FILES_GEOMETRY=1 \
  "$FILES" "$OPEN_DIR" > "$OUT/files.log" 2>&1
poll_for 15 only_window "$FILES_APP" > /dev/null || fail "Files did not map"
poll_for 10 grep -qE 'geometry item fresh\.mkv( |$)' "$OUT/files.log" || fail "media item did not lay out"
run "$ANDROMEDA" settle > /dev/null
files=$(only_window "$FILES_APP")
jq -e --arg ws "$files_space" '.workspace == $ws and .focused and .active' <<< "$files" > /dev/null || fail "Files not focused in workspace 2"
read -r wx wy <<< "$(jq -r '[.x,.y]|@tsv' <<< "$files")"
read -r ix iy <<< "$(awk '/geometry item fresh\.mkv( |$)/ {print $(NF-1), $NF}' "$OUT/files.log" | tail -n1)"
win > "$OUT/before.json"
has_nonzero_position() {
  local pos
  pos=$(position)
  [[ $pos =~ ^[0-9]+$ ]] && (( pos >= 1000000 ))
}
# A nonzero sample prevents a reset to zero from looking like preservation.
if [[ $handler != cold ]]; then
  poll_for 8 has_nonzero_position || fail "original playhead did not advance"
  before_pos=$(position)
  [[ $before_pos =~ ^[0-9]+$ ]] || fail "could not read initial playhead"
fi
# Watch actual workspace notifications as well as final state. A brief jump
# followed by a restoration can otherwise pass an end-state-only check.
workspace_events=$OUT/workspaces.jsonl
spawn "$ANDROMEDA" subscribe workspaces > "$workspace_events" 2>"$OUT/subscribe.log"
watch_pid=$!
poll_for 5 grep -q '"workspaces"' "$workspace_events" || fail "workspace subscription did not start"
stay_here() {
  kill -0 "$watch_pid" 2>/dev/null || fail "workspace watcher exited"
  jq -es --arg ws "$files_space" '
    [.[] | select(.event=="workspaces")] | length>0 and
      all(.[]; [.data[] | select(.active) | .id] == [$ws])' "$workspace_events" > /dev/null ||
    fail "workspace left the initiating Files workspace during the Open"
}
case $gesture in
  enter)
    run "$POINTER" 1280 720 move "$((wx+ix))" "$((wy+iy))" click 272 pause 120 tap 28
    ;;
  double-click)
    run "$POINTER" 1280 720 move "$((wx+ix))" "$((wy+iy))" click 272 pause 90 click 272
    ;;
esac
if [[ $handler == cold ]]; then
  poll_for 12 test -s "$OUT/player-service-receipt" || fail "Files did not activate the packaged Player service"
  poll_for 15 track /fresh.mkv || fail "ordinary cold launch did not open the selected file"
  [[ $(player_set | jq length) == 1 ]] || fail "cold launch created duplicate Players"
  [[ $(active_space) == "$files_space" ]] || fail "cold launch switched workspace"
  stay_here
  echo "PASS cold default launch"
  exit 0
fi
if [[ $handler == cancel ]]; then
  poll_for 25 grep -q 'guarded Player Open terminal result: refused' "$OUT/files.log" ||
    fail "guarded decode refusal did not reach Files"
  [[ $(player_set | jq length) == 1 && $(active_space) == "$files_space" ]] || fail "refusal moved/created Player"
  track /original.mkv && status Playing && has_queue && same_bus_owner || fail "refusal changed the original session"
  stay_here
  echo "PASS decode refusal preserves original playback and queue"
  exit 0
fi
if [[ $handler == external ]]; then
  poll_for 8 test -s "$RECEIPT" || fail "external default handler did not receive the file"
  still_advancing() { local p; p=$(position); [[ $p =~ ^[0-9]+$ ]] && ((p > before_pos)); }
  poll_for 5 still_advancing || fail "original Player stalled"
  run "$ANDROMEDA" settle > /dev/null
  cmp -s "$RECEIPT" <(printf '%s\n' "$NEW") || fail "wrong or duplicate external file delivery"
  [[ $(player_set | jq length) == 1 && $(active_space) == "$files_space" ]] &&
    win | jq -e --arg id "$original_id" --arg ws "$original_space" \
      'any(.[]; .id==$id and .workspace==$ws and (.active|not))' > /dev/null ||
    fail "external open moved or created a Player"
  track /original.mkv && status Playing && has_queue && same_bus_owner || fail "external Open changed Player"
  stay_here
  echo "PASS external MIME handler received exactly one file; original Player unaffected ($gesture)"
  exit 0
fi
poll_for 15 track /fresh.mkv || fail "ordinary Files Open did not reach native Player"
poll_for 10 status Playing || fail "new file not playing"
run "$ANDROMEDA" settle > /dev/null
win > "$OUT/after.json"
same_bus_owner || fail "application owner changed instead of handling warm Open"

[[ $(active_space) == "$files_space" ]] || fail "opening Files switched away from the initiating workspace"
old_where=$(jq -r --arg id "$original_id" '.[] | select(.id==$id) | .workspace' "$OUT/after.json")
[[ $old_where == "$original_space" ]] || fail "old Player was moved or replaced"
new_id=$(jq -r --arg app "$APP" --arg ws "$files_space" --arg id "$original_id" \
  '.[] | select(.app_id==$app and .workspace==$ws and .id!=$id and .focused and .active) | .id' "$OUT/after.json")
[[ $(player_set | jq 'length') == 2 && -n $new_id ]] || fail "one fresh Player did not map and focus on the initiating workspace"

poll_for 8 has_nonzero_position || fail "first guarded document did not start advancing before repeat"
# A second document while both original windows still exist is the real
# repeat-open regression. Refocus Files locally before making the second gesture.
files_id=$(jq -r .id <<< "$files")
run "$ANDROMEDA" msg "window-focus:$files_id" > /dev/null
run "$ANDROMEDA" settle > /dev/null
files=$(only_window "$FILES_APP")
read -r wx wy <<< "$(jq -r '[.x,.y]|@tsv' <<< "$files")"
poll_for 10 grep -qE 'geometry item later\.mkv( |$)' "$OUT/files.log" || fail "later item not laid out"
read -r ix iy <<< "$(awk '/geometry item later\.mkv( |$)/ {print $(NF-1), $NF}' "$OUT/files.log" | tail -n1)"
if [[ $gesture == enter ]]; then
  run "$POINTER" 1280 720 move "$((wx+ix))" "$((wy+iy))" click 272 pause 120 tap 28
else
  run "$POINTER" 1280 720 move "$((wx+ix))" "$((wy+iy))" click 272 pause 90 click 272
fi
poll_for 20 track /later.mkv || fail "consecutive guarded Open did not play the second selected document"
both_reported_opened() { [[ $(grep -Fc 'guarded Player Open terminal result: opened' "$OUT/files.log" || true) == 2 ]]; }
poll_for 5 both_reported_opened || fail "both guarded requests must report terminal opened exactly once"
win > "$OUT/repeat.json"
third_id=$(jq -r --arg app "$APP" --arg ws "$files_space" --arg a "$original_id" --arg b "$new_id"   '.[] | select(.app_id==$app and .workspace==$ws and .id!=$a and .id!=$b and .focused and .active) | .id' "$OUT/repeat.json")
[[ $(player_set | jq length) == 3 && -n $third_id ]] || fail "repeat did not preserve both previous Players"
stay_here
run "$ANDROMEDA" msg "window-close:$third_id" > /dev/null
# MPRIS is process-wide and falls back to A when C closes. It does not
# follow ordinary focus. Closing the exact B window emits B's own native
# saveResume event; assert its file and parked position from that event.
resume_lines() { grep -F "resume $NEW at " "$OUT/player.log" || true; }
resume_position() { resume_lines | tail -n1 | sed -En 's/.* at ([0-9]+\.[0-9]+) s.*/\1/p'; }
resume_count() { grep -Fc "resume $NEW at " "$OUT/player.log" || true; }
b_position_recorded() { [[ -n $(resume_position) ]]; }
poll_for 5 b_position_recorded || fail "first guarded window never reported its media position"
parked_pos=$(resume_position)
previous_saves=$(resume_count)
sleep 1.2
run "$ANDROMEDA" msg "window-close:$new_id" > /dev/null
closed_b_saved() { [[ $(resume_count) -gt $previous_saves ]]; }
poll_for 8 closed_b_saved || fail "closing first guarded window did not save its exact fresh.mkv"
closed_pos=$(resume_position)
awk -v before="$parked_pos" -v after="$closed_pos" 'BEGIN { d=after-before; exit !(d>=-0.01 && d<=0.21) }' ||
  fail "the first guarded document advanced during the repeat handoff ($parked_pos to $closed_pos)"
poll_for 10 track /original.mkv || fail "closing new Player did not recover old transport"
poll_for 5 status Paused || fail "previous Player was not paused"
poll_for 5 has_queue || fail "previous Player queue was not preserved"
after_pos=$(position)
[[ $after_pos =~ ^[0-9]+$ && $after_pos -ge $before_pos ]] || fail "previous Player playhead was lost"
[[ $(active_space) == "$files_space" ]] || fail "closing new Player switched out of Files"
same_bus_owner || fail "the original Player did not remain owner"
# CanGoNext alone only proves *some* successor exists. Ask the restored
# session for Next and verify the identity of the queued second file.
run env DBUS_SESSION_BUS_ADDRESS="$BUS_ADDRESS" gdbus call --session --timeout 2 \
  -d org.mpris.MediaPlayer2.andromeda.Player -o /org/mpris/MediaPlayer2 \
  -m org.mpris.MediaPlayer2.Player.Next >/dev/null
poll_for 8 track /original-next.mkv || fail "previous session's exact successor was lost"
stay_here
echo "PASS: two fresh guarded windows opened here; each previous file and its parked position survived"
