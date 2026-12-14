#!/bin/bash
set -euo pipefail
OUT=$PWD/artifacts/reuse
source tests/e2e/lib.sh
boot_headless 1
mkdir -p "$RUNTIME/photos"
for c in red green blue; do magick -size 1280x720 "xc:$c" "$RUNTIME/photos/$c.jpg"; done
open() { spawn env DBUS_SESSION_BUS_ADDRESS="$BUS_ADDRESS" "$VIEWER" "$@"; }
title() { run "$ANDROMEDA" windows --json | jq -er '[.. | objects | select(.app_id? == "dev.andromeda.Viewer") | .title] | select(length==1) | .[0]'; }
first() { [[ $(title) == *blue.jpg* ]]; }
second() { [[ $(title) == *red.jpg* ]]; }
open "$RUNTIME/photos/blue.jpg"
WAIT_S=10 wait_for "no first image" first
sleep 1
open "$RUNTIME/photos/blue.jpg" "$RUNTIME/photos/red.jpg"
sleep 2
shot before
run wtype -k Right
WAIT_S=5 wait_for "expected red, not next file green" second
sleep 1
shot after
echo "PASS existing photo stepped in the supplied set: $(title)"
