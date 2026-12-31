#!/usr/bin/env bash
# The eye on the lock screen (shell/src/shell/auth/lock_eye.h), with the settings untouched. No picture: a capture is
# black while locked, so the frames that the lock screen commits tell what moves (the pictures: lock_eye).
# E1: it peeks on its own once the session is locked. E2: then it is away, and the lock screen draws nothing.
# E3: the pointer brings it back, and it goes again. E4: with lockscreen.eye off, nothing moves on its own or for the
# pointer. Writes noctalia.log and andromeda.log to $OUT (default ./artifacts/lock-eye).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/lock-eye}
source "$(dirname "$0")/lib.sh"
rm -rf "$OUT"
boot_headless 1
CONFIG=$RUNTIME/home/.config/andromeda/shell/config.toml
# No transition: it would draw frames of its own. Centered: a pointer brings nothing but the eye there.
printf '\n[lockscreen]\nlayout = "centered"\ntransition = []\nface = false\nfingerprint = false\n' >> "$CONFIG"
KEYS=${KEYS:-$ROOT/compositor/build-debug/tests/pointer-client}

with_noctalia '
  KEYS='"$KEYS"'
  fail() { echo "FAIL: $*" >&2; grep "lock frame output=" "$OUT/andromeda.log" | tail -20 >&2 || true; exit 1; }
  msg() { "$NOCTALIA" msg "$@" 2>&1 || true; }
  locked() { msg status | grep -q "\"locked\": true"; }
  # The frames of the lock surface so far; the compositor logs them in groups, one line at most every 250 ms.
  frames() { grep "lock frame output=" "$OUT/andromeda.log" | sed "s/.*commits=//" | awk "{ n += \$1 } END { print n + 0 }"; }
  groups() { grep -c "lock frame output=" "$OUT/andromeda.log" || true; }
  # moves SECONDS: the frames drawn in that time.
  moves() { local n; n=$(frames); sleep "$1"; echo $(($(frames) - n)); }
  # At rest a minute that turns may draw the clock once, and that frame also logs what the last group left out.
  rests() { local n; n=$(groups); sleep "$1"; echo $(($(groups) - n)); }

  wtype -s 3600000 &
  sleep 0.3
  [[ $(msg session lock) == ok ]] || fail "lock refused"
  wait_for "did not lock" locked
  sleep 0.6 # real time: the first frames of the lock screen
  n=$(moves 4)
  ((n >= 20)) || fail "E1: only $n frames in the 4 s after the lock: the eye did not peek"
  echo "E1 pass: the eye peeks ($n frames)"
  sleep 1
  n=$(rests 6)
  ((n <= 2)) || fail "E2: $n groups of frames while the eye is away"
  echo "E2 pass: away, it costs no frames"
  "$KEYS" 1280 720 move 700 300 move 650 330 > /dev/null
  n=$(moves 2)
  ((n >= 10)) || fail "E3: only $n frames after the pointer moved"
  sleep 3
  n=$(rests 4)
  ((n <= 2)) || fail "E3: $n groups of frames after the pointer rested"
  echo "E3 pass: the pointer brings it, and it goes again"
  sed -i "s/^transition = \[\]/transition = []\neye = false/" "'"$CONFIG"'"
  sleep 1 # real time: the shell reads the change and lays the lock screen out
  n=$(groups)
  "$KEYS" 1280 720 move 500 300 move 450 330 > /dev/null
  sleep 3
  n=$(($(groups) - n))
  ((n <= 3)) || fail "E4: $n groups of frames with the eye off"
  echo "E4 pass: switched off, it stays away"
  echo PASS
'
