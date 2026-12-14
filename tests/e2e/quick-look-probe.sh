#!/usr/bin/env bash
set -euo pipefail
source "$(dirname "$0")/lib.sh"
boot_headless 1
H=$RUNTIME/home
SRC=$H/fixtures
mkdir -p "$SRC" "$H/.local/state/andromeda/dev.andromeda.Files"
printf '%s\n' '{"files":{"show_details":true}}' > "$H/.local/state/andromeda/dev.andromeda.Files/state.json"
python3 tests/e2e/quick-look-fixtures.py "$SRC"
envs=(env DBUS_SESSION_BUS_ADDRESS="$BUS_ADDRESS" HOME="$H" XDG_STATE_HOME="$H/.local/state" \
  XDG_CONFIG_HOME="$H/.config" XDG_CACHE_HOME="$H/.cache" LC_ALL=C.UTF-8 ANDROMEDA_LOG_LEVEL=debug \
  DESK_FILES_GEOMETRY=1 ANDROMEDA_PREVIEW_HELPER="$HELPER")
spawn "${envs[@]}" "$PREVIEW" > "$OUT/preview.log" 2>&1
APP=dev.andromeda.Files
PAPP=andromeda-preview
DBUS_SESSION_BUS_ADDRESS="$BUS_ADDRESS" gdbus monitor --session --dest org.gnome.NautilusPreviewer > "$OUT/dbus.log" 2>&1 &
spawn "${envs[@]}" "$FILES" "$SRC" > "$OUT/files.log" 2>&1
bus_owner() { busctl --address="$BUS_ADDRESS" status "$1" >/dev/null 2>&1; }
win() { run "$ANDROMEDA" windows --json | jq -c --arg app "$1" '[.. | objects | select(.app_id? == $app)][0] // empty'; }
mapped() { [[ -n $(win "$1") ]]; }
unmapped() { [[ -z $(win "$1") ]]; }
poll_for 10 bus_owner org.gnome.NautilusPreviewer || { cat "$OUT/preview.log"; exit 1; }
poll_for 10 mapped "$APP" || { cat "$OUT/files.log"; exit 1; }
action() { DBUS_SESSION_BUS_ADDRESS=$BUS_ADDRESS gdbus call --session -d "$APP" -o "/${APP//./\/}" \
  -m org.freedesktop.Application.ActivateAction "$1" "@av ${2:-[]}" '@a{sv} {}' > /dev/null; }
pick() { action select "[<['$1']>]"; sleep 0.5; }
key() { run wtype "$@"; sleep .65; }
snap() { shot "$1"; win "$PAPP" > "$OUT/$1.preview-window"; }
show() {
  if mapped "$PAPP"; then
    key -k Escape
    if mapped "$PAPP"; then key -k Escape; fi
    poll_for 5 unmapped "$PAPP" || { echo failed-to-close; return 1; }
  fi
  pick "$1"; key -k space
  poll_for 5 mapped "$PAPP" || { echo "FAIL no preview for $1"; return 1; }
  sleep 0.7
}
LOG=$OUT/files.log
wait_log 0 "listed [0-9]+ in" 10
if [[ $CASE == navigation ]]; then
  action go "[<'file://$SRC/walk'>]"
  wait_log 0 "location $SRC/walk" 5
  sleep .7
  show b.txt
  snap 01-walk-b
  key -k Left; snap 02-walk-left
  key -k Right; snap 03-walk-right
  key -k Down; snap 04-walk-down
  key -k Up; snap 05-walk-up
  key -k Escape; poll_for 5 unmapped "$PAPP" || exit 1
  key -k space; poll_for 5 mapped "$PAPP" || exit 1
  snap 06-walk-reopen
  key -k Escape; poll_for 5 unmapped "$PAPP" || exit 1
  action go "[<'file://$SRC'>]"
  sleep 1
  show sample.pdf
  snap 07-pdf-first
  key -k Page_Down; snap 08-pdf-second
  key -k Page_Up; snap 09-pdf-first
  key -M ctrl -k equal -m ctrl; snap 10-pdf-zoom
  key -M ctrl -k minus -m ctrl; snap 11-pdf-unzoom
  key -M ctrl -k 0 -m ctrl; snap 12-pdf-reset
  parent=$(win "$PAPP" | jq -er '.parent | select(type == "string" and length > 0)')
  entering() { win "$PAPP" | jq -e '.fullscreen == true and .parent == "" and .w == 1280 and .h == 720' >/dev/null; }
  exited() { win "$PAPP" | jq -e --arg parent "$parent" '.fullscreen == false and .parent == $parent' >/dev/null; }
  key -k f
  poll_for 8 entering || { echo "FAIL Files-parented Preview did not fullscreen"; win "$PAPP"; exit 1; }
  snap 13-fullscreen
  ! cmp -s "$OUT/12-pdf-reset.png" "$OUT/13-fullscreen.png" || { echo "FAIL fullscreen did not change pixels"; exit 1; }
  key -k Escape
  poll_for 8 exited || { echo "FAIL Escape did not return to the same Files parent"; win "$PAPP"; exit 1; }
  snap 14-windowed
  key -k f; poll_for 8 entering
  key -k f; poll_for 8 exited
  key -k f; poll_for 8 entering
  key -k Right
  poll_for 8 entering || { echo "FAIL preview reattached while walking fullscreen"; win "$PAPP"; exit 1; }
  key -k Escape; poll_for 8 exited
  key -k Escape; poll_for 8 unmapped "$PAPP"
  echo "PASS F and Escape with Files parent; toggle, walk without reparenting, restore the same parent and close"
  show no-permission.txt; snap 15-denied
  show broken.pdf; snap 16-broken
  show unknown.zzz; snap 17-unknown
else
  for sample in story.md table.csv code.py binary.txt; do
    if mapped "$PAPP"; then
      key -k Escape
      poll_for 5 unmapped "$PAPP" || exit 1
    fi
    pick "$sample"
    sleep .7; snap "files-$sample"
    show "$sample"; snap "quick-look-$sample"
  done
  key -k Escape; poll_for 5 unmapped "$PAPP" || exit 1
  # Use the native FileChooser request and the real picker without relying on the desktop portal's service activation files.
  spawn "${envs[@]}" "$FILES" --picker > "$OUT/picker.log" 2>&1
  PORTAL=org.freedesktop.impl.portal.desktop.andromeda.Files
  poll_for 10 bus_owner "$PORTAL"
  opts=$(python3 -c 'import os,sys; print("{\x27current_folder\x27: <["+ ", ".join("byte "+str(x) for x in os.fsencode(sys.argv[1])+b"\0") + "]>}")' "$SRC")
  DBUS_SESSION_BUS_ADDRESS="$BUS_ADDRESS" gdbus call --session -d "$PORTAL" -o /org/freedesktop/portal/desktop \
    -m org.freedesktop.impl.portal.FileChooser.OpenFile /org/freedesktop/portal/desktop/request/andromeda/probe \
    dev.andromeda.Probe "" "Open" "$opts" > "$OUT/picker-response.log" 2>&1 &
  APP=dev.andromeda.Files.Picker
  poll_for 10 mapped "$APP" || { cat "$OUT/picker.log" "$OUT/picker-response.log"; exit 1; }
  sleep 1
  for sample in story.md table.csv code.py; do pick "$sample"; sleep .7; snap "picker-$sample"; done
fi
