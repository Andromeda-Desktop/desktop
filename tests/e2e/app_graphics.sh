#!/usr/bin/env bash
# The graphics card for an app, on a pretend computer with a power-saving card and a fast one: the launcher, the dock and
# a desktop shortcut offer the fast card, an app started on it gets that card's setting, the lasting choice is kept, and
# a computer with one card shows none of it. Menu shots, light and dark, go to $OUT (default ./artifacts/app-graphics).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/app-graphics}
source "$(dirname "$0")/lib.sh"
export POINTER=$ROOT/compositor/build-debug/tests/pointer-client
boot_headless 1
home=$RUNTIME/home
export RECEIVED=$RUNTIME/received CHOICES=$home/.config/andromeda/app-graphics.conf DESK=$home/Desktop

# pci SLOT VENDOR CLASS [DRIVER BOOT]: a device under the pretend /sys.
export ANDROMEDA_TEST_SYSFS=$RUNTIME/sys
pci() {
  local dir=$ANDROMEDA_TEST_SYSFS/bus/pci/devices/$1
  mkdir -p "$dir"
  echo "$2" > "$dir/vendor"
  echo "$3" > "$dir/class"
  [[ -n ${4:-} ]] || return 0
  echo "$5" > "$dir/boot_vga"
  ln -s "../../drivers/$4" "$dir/driver"
  mkdir -p "$dir/drm/renderD128"
}
pci 0000:00:02.0 0x8086 0x030000 i915 1
pci 0000:03:00.0 0x1002 0x030000 amdgpu 0

mkdir -p "$home/.local/share/applications" "$DESK"
printf '#!/bin/sh\nprintf "%%s\\n" "card:$DRI_PRIME" > "%s"\n' "$RECEIVED" > "$RUNTIME/painter"
chmod +x "$RUNTIME/painter"
cat > "$home/.local/share/applications/painter.desktop" <<ENTRY
[Desktop Entry]
Type=Application
Name=Painter
Icon=applications-graphics
Exec=$RUNTIME/painter
ENTRY
cp "$home/.local/share/applications/painter.desktop" "$DESK/painter.desktop"
cat >> "$home/.config/andromeda/shell/config.toml" <<'CONFIG'

[desktop_icons]
enabled = true
start_corner = "top_right"

[dock]
enabled = true
position = "bottom"
hide = "never"
launcher_position = "none"
show_trash = false
show_running = false
pinned = ["painter"]
CONFIG

with_noctalia '
  WAIT_S=5
  fail() { echo "FAIL: $*"; exit 1; }
  wtype -s 3600000 &
  point() { "$POINTER" 1280 720 "$@" > /dev/null; settle_shell; }
  got() { [[ -s $RECEIVED && $(cat "$RECEIVED") == "$1" ]]; }
  area=$("$ANDROMEDA" outputs --json | jq -c ".[0].usable_area")
  icon_x=$(( $(jq -r ".x + .width" <<< "$area") - 16 - 48 ))
  icon_y=$(( $(jq -r .y <<< "$area") + 16 + 40 ))
  dock_y=$(( 720 - 36 ))

  open_launcher painter
  wtype -k Return
  wait_for "Painter did not start from the launcher" got "card:"
  rm "$RECEIVED"

  # The shot of each menu, dark then light.
  for mode in dark light; do
    "$NOCTALIA" msg theme-mode-set "$mode" > /dev/null
    settle_shell; sleep 0.5
    open_launcher painter
    wtype -M ctrl -k k -m ctrl; settle_shell
    stable_grim "$OUT/launcher-$mode.png"
    "$NOCTALIA" msg panel-close > /dev/null; settle_shell
    point move 640 "$dock_y" click 273
    stable_grim "$OUT/dock-$mode.png"
    point tap 1
    point move "$icon_x" "$icon_y" click 273
    stable_grim "$OUT/desktop-$mode.png"
    point tap 1
  done

  # Once.
  open_launcher painter
  wtype -M ctrl -k k -m ctrl; settle_shell
  wtype "open on fast"; settle_shell
  wtype -k Return
  wait_for "Open on Fast Graphics Card did not start it there" got "card:pci-0000_03_00_0"
  rm "$RECEIVED"
  [[ ! -e $CHOICES ]] || fail "opening it once saved a choice"

  # Always: kept, and followed from every place.
  open_launcher painter
  wtype -M ctrl -k k -m ctrl; settle_shell
  wtype "always use fast"; settle_shell
  wtype -k Return
  wait_for "Always Use Fast Graphics Card was not saved" grep -q "^Fast=painter;" "$CHOICES"
  "$NOCTALIA" msg panel-close > /dev/null; settle_shell
  point move 640 "$dock_y" click 272
  wait_for "the dock did not start it on the fast card" got "card:pci-0000_03_00_0"
  rm "$RECEIVED"
  point move 640 "$dock_y" click 273
  stable_grim "$OUT/dock-always-light.png"
  point tap 1

  # One card: nothing to choose, and the saved choice changes nothing.
  mv "$ANDROMEDA_TEST_SYSFS/bus/pci/devices/0000:03:00.0" "$RUNTIME/unplugged"
  open_launcher painter
  wtype -M ctrl -k k -m ctrl; settle_shell
  stable_grim "$OUT/launcher-one-card.png"
  "$NOCTALIA" msg panel-close > /dev/null; settle_shell
  point move 640 "$dock_y" click 272
  wait_for "the dock did not start it on the only card" got "card:"
'
echo "PASS; artifacts: $OUT"
