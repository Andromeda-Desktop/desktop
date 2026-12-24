#!/usr/bin/env bash
# lockscreen.enabled = false written while the session is locked does not unlock it: a face match still has to, and
# only the next lock request is refused. Writes calls.txt, noctalia.log, mock.log to $OUT (default
# ./artifacts/lock-config-off).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/lock-config-off}
source "$(dirname "$0")/lib.sh"
rm -rf "$OUT"
boot_headless 1
printf '\n[lockscreen]\nface = true\nface_on_request = false\n' >> "$RUNTIME/home/.config/andromeda/shell/config.toml"

MOCK="$(cd "$(dirname "$0")" && pwd)/mock_gaze.py"
with_noctalia '
  fail() { echo "FAIL: $*" >&2; exit 1; }
  msg() { "$NOCTALIA" msg "$@" 2>&1 || true; }
  bus() { busctl --address="$DBUS_SYSTEM_BUS_ADDRESS" "$@"; }
  WAIT_S=5
  locked() { msg status | grep -q "\"locked\": true"; }
  unlocked() { msg status | grep -q "\"locked\": false"; }
  refused() { [[ $(msg session lock) == "error: lock screen disabled" ]]; }

  kill %1; wait %1 2> /dev/null || true
  python3 '"$MOCK"' "$OUT/calls.txt" >> "$OUT/mock.log" 2>&1 &
  wait_for "the mock did not start" bus status com.gundulabs.Gaze
  "$NOCTALIA" > "$OUT/noctalia.log" 2>&1 &
  poll_for 10 "$NOCTALIA" msg settings-close > /dev/null 2>&1 || true
  wtype -s 3600000 &
  sleep 0.3

  [[ $(msg session lock) == ok ]] || fail "lock refused"
  wait_for "did not lock" locked
  wait_for "face verify did not start" grep -q "^VerifyStartFor" "$OUT/calls.txt"

  sed -i "s/^\[lockscreen\]$/[lockscreen]\nenabled = false/" "$HOME/.config/andromeda/shell/config.toml"
  wait_for "the shell did not read the new config" refused
  sleep 1
  locked || fail "switching the lock screen off unlocked the session"

  bus call com.gundulabs.Gaze /com/gundulabs/Gaze dsk.test.Gaze Finish sssb verify-match usable usable true
  wait_for "a face match did not unlock" unlocked
  refused || fail "the lock screen locked again while switched off"
  echo "PASS"
'
