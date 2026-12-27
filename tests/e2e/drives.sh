#!/usr/bin/env bash
# Removable drives mount themselves through UDisks2: with a mock org.freedesktop.UDisks2 on the test's private system
# bus, a hotplugged filesystem with HintAuto is mounted and announced, a system filesystem is left alone, and the
# notification's click opens the drive (the default action). Its Eject button powers the drive off and says that it can
# be unplugged, and a drive that does not mount says so. Writes calls.txt to $OUT (default ./artifacts/drives).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/drives}
source "$(dirname "$0")/lib.sh"
boot_headless 1
: > "$OUT/calls.txt"

MOCK="$(cd "$(dirname "$0")" && pwd)/mock_udisks.py"
with_noctalia '
  kill %1; wait %1 2> /dev/null || true
  python3 '"$MOCK"' "$OUT/calls.txt" > "$OUT/mock.log" 2>&1 &
  mock=$!
  poll_for 5 grep -q ready "$OUT/mock.log" || true
  "$NOCTALIA" > "$OUT/noctalia.log" 2>&1 &
  shell=$!
  poll_for 10 "$NOCTALIA" msg settings-close > /dev/null 2>&1 || true
  plug() {
    busctl --address="$DBUS_SYSTEM_BUS_ADDRESS" call org.freedesktop.UDisks2 /org/freedesktop/UDisks2 \
      dsk.test.UDisks Plug sbb "$1" "$2" "$3" > /dev/null
  }
  plug SYSTEMFS true true
  plug USBSTICK true false
  poll_for 5 grep -q "mounted USBSTICK" "$OUT/noctalia.log" || true
  grep -q "mounted USBSTICK at /run/media/test/USBSTICK" "$OUT/noctalia.log" \
    || { echo "FAIL: the removable drive was not mounted"; exit 1; }
  grep -q "Mount SYSTEMFS" "$OUT/calls.txt" && { echo "FAIL: a system filesystem was mounted"; exit 1; }
  "$NOCTALIA" msg notification-action-latest eject > /dev/null
  poll_for 5 grep -q "ejected USBSTICK" "$OUT/noctalia.log" || true
  grep -q "ejected USBSTICK" "$OUT/noctalia.log" || { echo "FAIL: Eject did not end with the drive ready to unplug"; exit 1; }
  grep -q "PowerOff USBSTICK" "$OUT/calls.txt" || { echo "FAIL: Eject did not power the drive off"; exit 1; }
  grim "$OUT/ejected.png"
  plug BROKEN true false
  poll_for 5 grep -q "mount .*BROKEN failed" "$OUT/noctalia.log" || true
  grep -q "mount .*BROKEN failed" "$OUT/noctalia.log" || { echo "FAIL: the broken drive mounted"; exit 1; }
  sleep 1
  grim "$OUT/mount-failed.png"
  kill "$mock" "$shell"
'
echo "PASS: $(tr '\n' ',' < "$OUT/calls.txt"); artifacts: $OUT"
