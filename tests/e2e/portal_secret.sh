#!/usr/bin/env bash
# xdg-desktop-portal offers org.freedesktop.portal.Secret with our portals.conf: Flatpak apps keep the key of their saved
# sign-ins there. GNOME Keyring names only GNOME in its .portal file, so without its line in the conf no app gets a key.
set -euo pipefail
source "$(dirname "$0")/lib.sh"
PORTAL=${PORTAL:-/usr/lib/xdg-desktop-portal}
fail() { echo "FAIL: $*"; exit 1; }

# With XDG_DESKTOP_PORTAL_DIR set, the portals.conf is read from that folder too.
mkdir -p "$RUNTIME/portals" "$RUNTIME/home"
cp "$ROOT/portal/data/andromeda-portals.conf" "$RUNTIME/portals/"
printf '[portal]\nDBusName=org.freedesktop.secrets\nInterfaces=org.freedesktop.impl.portal.Secret\nUseIn=gnome\n' \
  > "$RUNTIME/portals/gnome-keyring.portal"

dbus-daemon --config-file="$ROOT/tests/e2e/private-bus.conf" --nofork --print-address=3 3> "$RUNTIME/bus.address" &
poll_for 5 test -s "$RUNTIME/bus.address" || fail "dbus-daemon did not start"
BUS=$(< "$RUNTIME/bus.address")
run env DBUS_SESSION_BUS_ADDRESS="$BUS" XDG_CURRENT_DESKTOP=andromeda XDG_DESKTOP_PORTAL_DIR="$RUNTIME/portals" \
  "$PORTAL" --verbose > "$RUNTIME/portal.log" 2>&1 &

offered() {
  DBUS_SESSION_BUS_ADDRESS=$BUS gdbus introspect --session -d org.freedesktop.portal.Desktop -o /org/freedesktop/portal/desktop \
    2> /dev/null | grep -q "interface org.freedesktop.portal.$1 "
}
# The last interfaces appear a moment after the name.
poll_for 20 offered Secret || { tail -n 20 "$RUNTIME/portal.log"; fail "the Secret portal is not offered"; }
echo "pass portal_secret"
