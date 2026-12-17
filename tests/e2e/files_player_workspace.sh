#!/usr/bin/env bash
# Ordinary Files -> installed native Player, on two workspaces in a private desktop.
# OPEN_GESTURE=keyboard or pointer. STOCK_EXPECTATION=old is a baseline-only
# contrast; default expects safe separate playback, preserving the old queue.
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/files-player-workspace}
source "$(dirname "$0")/lib.sh"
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
boot_headless 1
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
mkdir -p "$OPEN_DIR" "$HOME_DIR/.local/share/applications" "$RUNTIME/bin"
ln -s "$(realpath "$PLAYER")" "$RUNTIME/bin/andromeda-player"
export PATH="$RUNTIME/bin:$PATH"
export LC_ALL=C.UTF-8
install -m 644 "$ROOT/apps/player/data/$APP.desktop" "$HOME_DIR/.local/share/applications/"
# Use the real desktop entry and default-handler lookup, not a direct Open call.
printf '[Default Applications]\nvideo/x-matroska=%s.desktop;\n[Added Associations]\nvideo/x-matroska=%s.desktop;\n' \
  "$APP" "$APP" > "$HOME_DIR/.config/mimeapps.list"
run gio mime video/x-matroska | tee "$OUT/mime-default.txt"
grep -Fq "Default application for “video/x-matroska”: $APP.desktop" "$OUT/mime-default.txt" || fail "Player did not resolve as the selected test MIME handler"
ffmpeg -hide_banner -loglevel error -nostdin -f lavfi -i color=c=0x133d62:size=320x240:rate=12 \
  -f lavfi -i sine=frequency=440 -t 60 -c:v libx264 -preset ultrafast -c:a aac "$OLD"
ln "$OLD" "$QUEUE"
ln "$OLD" "$NEW"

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
poll_for 8 has_nonzero_position || fail "original playhead did not advance"
before_pos=$(position)
[[ $before_pos =~ ^[0-9]+$ ]] || fail "could not read initial playhead"
case ${OPEN_GESTURE:-keyboard} in
  keyboard)
    run "$POINTER" 1280 720 move "$((wx+ix))" "$((wy+iy))" click 272 pause 120 tap 28
    ;;
  pointer)
    run "$POINTER" 1280 720 move "$((wx+ix))" "$((wy+iy))" click 272 pause 90 click 272
    ;;
  *) fail "unknown OPEN_GESTURE" ;;
esac
poll_for 15 track /fresh.mkv || fail "ordinary Files Open did not reach native Player"
poll_for 10 status Playing || fail "new file not playing"
run "$ANDROMEDA" settle > /dev/null
win > "$OUT/after.json"
same_bus_owner || fail "application owner changed instead of handling warm Open"

if [[ ${STOCK_EXPECTATION:-} == old ]]; then
  [[ $(active_space) == "$original_space" ]] || fail "baseline did not switch to old workspace"
  jq -e --arg app "$APP" --arg id "$original_id" \
    '[.[] | select(.app_id==$app)] | length == 1 and .[0].id==$id and .[0].focused and .[0].active' "$OUT/after.json" > /dev/null ||
    fail "baseline did not focus the old Player window"
  ! has_queue || fail "baseline unexpectedly preserved the original queue in its active session"
  echo "BASELINE: real Files -> native Player reused old window, switched workspace, and replaced queue"
  exit 0
fi

[[ $(active_space) == "$files_space" ]] || fail "opening Files switched away from the initiating workspace"
old_where=$(jq -r --arg id "$original_id" '.[] | select(.id==$id) | .workspace' "$OUT/after.json")
[[ $old_where == "$original_space" ]] || fail "old Player was moved or replaced"
new_id=$(jq -r --arg app "$APP" --arg ws "$files_space" --arg id "$original_id" \
  '.[] | select(.app_id==$app and .workspace==$ws and .id!=$id and .focused and .active) | .id' "$OUT/after.json")
[[ $(player_set | jq 'length') == 2 && -n $new_id ]] || fail "one fresh Player did not map and focus on the initiating workspace"

run "$ANDROMEDA" msg "window-close:$new_id" > /dev/null
poll_for 10 track /original.mkv || fail "closing new Player did not recover old transport"
poll_for 5 status Paused || fail "previous Player was not paused"
poll_for 5 has_queue || fail "previous Player queue was not preserved"
after_pos=$(position)
[[ $after_pos =~ ^[0-9]+$ && $after_pos -ge $before_pos ]] || fail "previous Player playhead was lost"
[[ $(active_space) == "$files_space" ]] || fail "closing new Player switched out of Files"
same_bus_owner || fail "the original Player did not remain owner"
echo "PASS: native Files opened one fresh Player here; previous window, queue and paused playhead survived"
