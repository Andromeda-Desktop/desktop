#!/usr/bin/env bash
set -euo pipefail
source "$(dirname "$0")/lib.sh"
boot_headless 1
printf '\n[output.HEADLESS-1]\nmode = "1920x1080@60"\nscale = 1\n' >> "$RUNTIME/andromeda.toml"
run "$ANDROMEDA" msg config-reload >/dev/null
sleep 1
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
  key -k f; snap 13-fullscreen
  key -k Escape; snap 14-windowed
  show no-permission.txt; snap 15-denied
  show broken.pdf; snap 16-broken
  show unknown.zzz; snap 17-unknown
else
  # Reach the actual responsive Details side panel, without changing its width threshold.
  for _ in 1 2 3 4 5; do
    n=$(win "$APP" | jq .w)
    [[ "$n" -ge 1380 && "$n" -le 1520 ]] && break
    frac=$(awk -v n="$n" 'BEGIN {printf "%+.5f",(1440-n)/1904.0}')
    run "$ANDROMEDA" msg "window-modify-width-right:$frac" >/dev/null
    sleep .35
    run "$ANDROMEDA" settle >/dev/null
  done
  win "$APP" | jq -e '.w>=1380 and .w<=1520' || { echo 'FAIL did not fit the whole Details pane on screen'; exit 1; }
  win "$APP" > "$OUT/files-wide.json"
  if ! grep -q 'details pane on mode docked' "$OUT/files.log"; then key -M alt -k p -m alt; fi
  grep -q 'details pane on mode docked' "$OUT/files.log" || { echo 'FAIL details panel did not dock'; cat "$OUT/files-wide.json"; exit 1; }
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
  # Go through the real public portal. The private backend correctly rejects direct callers.
  mkdir -p "$RUNTIME/portals" "$H/.config/xdg-desktop-portal"
  cp "$ROOT/apps/files/data/andromeda-files.portal" "$RUNTIME/portals/"
  printf '[preferred]\ndefault=none\norg.freedesktop.impl.portal.FileChooser=andromeda-files\n' \
    > "$H/.config/xdg-desktop-portal/andromeda-portals.conf"
  spawn "${envs[@]}" "$FILES" --picker > "$OUT/picker.log" 2>&1
  PORTAL=org.freedesktop.impl.portal.desktop.andromeda.Files
  poll_for 10 bus_owner "$PORTAL"
  portal="$(dpkg -L xdg-desktop-portal | grep -E '/(libexec|lib)/xdg-desktop-portal XDG_DESKTOP_PORTAL_DIR="$RUNTIME/portals" \
    "$portal" --verbose > "$OUT/portal.log" 2>&1
  poll_for 10 bus_owner org.freedesktop.portal.Desktop || { cat "$OUT/portal.log"; exit 1; }
  sed '/dialog.set_filters(filters)/d' "$ROOT/tests/e2e/gtk_file_dialog.py" > "$RUNTIME/gtk-probe.py"
  spawn "${envs[@]}" GTK_A11Y=none GDK_DEBUG=portals python3 "$RUNTIME/gtk-probe.py" open "$SRC" \
    > "$OUT/picker-response.log" 2>&1
  APP=dev.andromeda.Files.Picker
  poll_for 10 mapped "$APP" || { cat "$OUT/picker.log" "$OUT/portal.log" "$OUT/picker-response.log"; exit 1; }
  sleep .8
  if ! grep -q 'details pane on' "$OUT/picker.log"; then key -M alt -k p -m alt; fi
  for sample in story.md table.csv code.py; do pick "$sample"; sleep .7; snap "picker-$sample"; done
  key -k Escape
fi
 | tail -n 1)"
  [[ -n "$portal" && -x "$portal" ]] || { dpkg -L xdg-desktop-portal; exit 1; }
  spawn "${envs[@]}" XDG_CURRENT_DESKTOP=andromeda XDG_DESKTOP_PORTAL_DIR="$RUNTIME/portals" \
    /usr/lib/xdg-desktop-portal --verbose > "$OUT/portal.log" 2>&1
  poll_for 10 bus_owner org.freedesktop.portal.Desktop || { cat "$OUT/portal.log"; exit 1; }
  sed '/dialog.set_filters(filters)/d' "$ROOT/tests/e2e/gtk_file_dialog.py" > "$RUNTIME/gtk-probe.py"
  spawn "${envs[@]}" GTK_A11Y=none GDK_DEBUG=portals python3 "$RUNTIME/gtk-probe.py" open "$SRC" \
    > "$OUT/picker-response.log" 2>&1
  APP=dev.andromeda.Files.Picker
  poll_for 10 mapped "$APP" || { cat "$OUT/picker.log" "$OUT/portal.log" "$OUT/picker-response.log"; exit 1; }
  sleep .8
  if ! grep -q 'details pane on' "$OUT/picker.log"; then key -M alt -k p -m alt; fi
  for sample in story.md table.csv code.py; do pick "$sample"; sleep .7; snap "picker-$sample"; done
  key -k Escape
fi
