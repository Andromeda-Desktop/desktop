#!/bin/sh
# Runs accounts_service_test on a private bus that can start the test's own stand-in for accounts-daemon.
set -eu
dir=$(mktemp -d "${TMPDIR:-/tmp}/accounts-service.XXXXXX")
trap 'rm -rf "$dir"' EXIT
mkdir -m 700 "$dir/run" "$dir/services" "$dir/home"
: >"$dir/home/.face"
cat >"$dir/services/org.freedesktop.Accounts.service" <<EOF
[D-BUS Service]
Name=org.freedesktop.Accounts
Exec=$1 serve $dir/asked
EOF
cat >"$dir/bus.conf" <<EOF
<busconfig>
  <type>session</type>
  <listen>unix:tmpdir=$dir/run</listen>
  <auth>EXTERNAL</auth>
  <servicedir>$dir/services</servicedir>
  <policy context="default">
    <allow send_destination="*" eavesdrop="true"/>
    <allow eavesdrop="true"/>
    <allow own="*"/>
  </policy>
</busconfig>
EOF
for part in idle change; do
  rm -f "$dir/asked"
  HOME="$dir/home" dbus-run-session --config-file="$dir/bus.conf" -- \
    sh -c 'export DBUS_SYSTEM_BUS_ADDRESS="$DBUS_SESSION_BUS_ADDRESS"; exec "$@"' sh "$1" "$part" "$dir/asked"
done
