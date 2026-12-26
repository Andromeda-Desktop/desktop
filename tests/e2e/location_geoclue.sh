#!/usr/bin/env bash
# Auto-locate goes through GeoClue, which the bus starts when it is first asked, as on a real system: with a stand-in
# GeoClue that the test bus can start, turning auto_locate on makes the shell ask for a client, name itself and a
# city-level accuracy, start it, and adopt the location GeoClue reports, which location-status then prints as the system
# location. No IP lookup is made. Turning auto_locate off stops the client. Writes geoclue.log, steps.txt, and
# noctalia.log to $OUT (default ./artifacts/location-geoclue).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/location-geoclue}
source "$(dirname "$0")/lib.sh"
mkdir -p "$OUT" "$RUNTIME/dbus-services"
rm -f "$OUT/geoclue.log" "$OUT/steps.txt"
sed "s|</busconfig>|<servicedir>$RUNTIME/dbus-services</servicedir></busconfig>|" \
  "$ROOT/tests/e2e/private-bus.conf" > "$RUNTIME/activation-bus.conf"
# The stand-in asks for the system bus, which is the bus that starts it.
cat > "$RUNTIME/dbus-services/org.freedesktop.GeoClue2.service" <<SERVICE
[D-BUS Service]
Name=org.freedesktop.GeoClue2
Exec=/bin/sh -c 'DBUS_SYSTEM_BUS_ADDRESS="\$DBUS_STARTER_ADDRESS" exec /usr/bin/python3 "\$0" "\$1"' "$ROOT/tests/e2e/mock_geoclue.py" "$OUT/geoclue.log"
SERVICE
PRIVATE_BUS_CONFIG="$RUNTIME/activation-bus.conf" boot_headless 1

with_noctalia '
  fail() { echo "FAIL: $*" >&2; exit 1; }
  msg() { "$NOCTALIA" msg "$@" 2>&1 || true; }
  step() { printf "%s\n" "$*" >> "$OUT/steps.txt"; }
  CONFIG=$RUNTIME/home/.config/andromeda/shell/config.toml

  [[ $(msg location-status) == none ]] || fail "a location before auto-locate was on: $(msg location-status)"
  [[ ! -e $OUT/geoclue.log ]] || fail "GeoClue was started before auto-locate was on"

  printf "\n[location]\nauto_locate = true\n" >> "$CONFIG"
  wait_for "no location from GeoClue: $(msg location-status)" eval "[[ \$(msg location-status) == \"27.7172 85.3240 System location: Kathmandu\" ]]"
  step "resolved: $(msg location-status)"
  grep -q "set DesktopId=dev.andromeda.Settings" "$OUT/geoclue.log" || fail "the shell did not name itself to GeoClue"
  grep -q "set RequestedAccuracyLevel=4" "$OUT/geoclue.log" || fail "the shell did not ask for city accuracy"
  grep -q "call org.freedesktop.GeoClue2.Client.Start" "$OUT/geoclue.log" || fail "the shell did not start its client"
  ! grep -q "api.noctalia.dev" "$OUT/noctalia.log" || fail "an IP lookup was made while GeoClue was available"
  step "asked GeoClue with DesktopId and city accuracy; no IP lookup"

  sed -i "s/^auto_locate = true/auto_locate = false/" "$CONFIG"
  wait_for "auto-locate off did not stop the GeoClue client" grep -q "call org.freedesktop.GeoClue2.Client.Stop" "$OUT/geoclue.log"
  step "stopped when auto-locate was turned off"
'
cat "$OUT/steps.txt"
echo "PASS; artifacts: $OUT"
