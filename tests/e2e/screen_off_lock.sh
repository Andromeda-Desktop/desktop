#!/usr/bin/env bash
# No wrong password: the headless shell checks it with the real PAM login stack, and faillock counts it.
# lockscreen.lock_after_screen_off (on by default): waking the screen at once keeps the session open; a screen that
# stays off locks it after 5 seconds, and the lock is still there after a wake. Writes noctalia.log to $OUT (default
# ./artifacts/screen-off-lock).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/screen-off-lock}
source "$(dirname "$0")/lib.sh"
rm -rf "$OUT"
boot_headless 1
cat > "$RUNTIME/home/.config/andromeda/shell/config.toml" <<'TOML'
[shell]
setup_wizard_enabled = false
TOML

with_noctalia '
  fail() { echo "FAIL: $*" >&2; exit 1; }
  msg() { "$NOCTALIA" msg "$@" 2>&1 || true; }
  locked() { msg status | grep -q "\"locked\": true"; }
  power() {
    local mark
    mark=$(wc -l < "$OUT/andromeda.log")
    msg "$1" > /dev/null
    wait_for "$1 did nothing" log_since "$OUT/andromeda.log" "$mark" "$2"
  }

  power dpms-off "powered off"
  sleep 1
  power dpms-on "applied mode="
  sleep 6
  ! locked || fail "a screen woken at once locked the session"

  power dpms-off "powered off"
  sleep 1
  ! locked || fail "the session locked before the delay"
  wait_for "the dark screen did not lock the session" locked
  power dpms-on "applied mode="
  sleep 1
  locked || fail "waking the screen unlocked the session"
  echo "PASS"
'
