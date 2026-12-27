#!/usr/bin/env bash
# Switch user, the lock process's side (`andromeda-shell lock`): System1's Leaving(uid) locks the session of that user.
# P1: with the lock screen off it still locks, while a lock request is refused and another uid's signal does nothing.
# P2: a lock in its passwordless moment (grace_period_seconds) gives it up: a key no longer unlocks.
# P3: the finger and face readers rest while somebody else is at the screen, and a match that comes in then opens
# nothing; they listen again for the person who is back.
# P4: a user who left with Ctrl+Alt+F-key has no output any more (the compositor drops them on a VT switch): Leaving
# locks the session before an output is back, and then the lock screen draws there.
# Writes lock-*.log, andromeda.log, mock.log and calls.txt to $OUT (default ./artifacts/lock-switch-user).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/lock-switch-user}
source "$(dirname "$0")/lib.sh"
rm -rf "$OUT"
boot_headless 1
printf '\n[lockscreen]\nenabled = false\nface = true\nface_on_request = false\ngrace_period_seconds = 60\n' \
  >> "$RUNTIME/home/.config/andromeda/shell/config.toml"

HERE="$(cd "$(dirname "$0")" && pwd)"
with_noctalia '
  fail() { echo "FAIL: $*" >&2; grim "$OUT/fail.png" 2> /dev/null || true; exit 1; }
  WAIT_S=5
  count() { grep -c "$1" "$OUT/andromeda.log" || true; }
  reached() { [[ $(count "$1") -ge $2 ]]; }
  sys() { busctl --address="$DBUS_SYSTEM_BUS_ADDRESS" "$@"; }
  gaze() { sys call com.gundulabs.Gaze /com/gundulabs/Gaze dsk.test.Gaze "$@" > /dev/null; }
  verifying() { [[ $(grep -c "^VerifyStartFor" "$OUT/calls.txt" 2> /dev/null || true) -ge $1 ]]; }
  served() { busctl --user status org.andromeda.Lock1 > /dev/null 2>&1; }
  lock() { busctl --user call org.andromeda.Lock1 /org/andromeda/Lock1 org.andromeda.Lock1 Lock s user; }
  come() { sys call org.andromeda.System1 /org/andromeda/System1/People test.People Come u "$1" > /dev/null; }
  leave() { sys call org.andromeda.System1 /org/andromeda/System1/People test.People Leave u "$1" > /dev/null; }
  start_lock() { "$NOCTALIA" lock > "$OUT/lock-$1.log" 2>&1 & lockpid=$!; wait_for "org.andromeda.Lock1 is not served" served; }

  kill %1; wait %1 2> /dev/null || true
  python3 '"$HERE"'/mock_gaze.py "$OUT/calls.txt" >> "$OUT/mock.log" 2>&1 &
  python3 '"$HERE"'/mock_people.py >> "$OUT/mock.log" 2>&1 &
  wait_for "mock_gaze did not start" sys status com.gundulabs.Gaze
  wait_for "mock_people did not start" sys status org.andromeda.System1
  # A keyboard must exist before the lock surface maps, or the surface never receives keyboard focus.
  wtype -s 3600000 &
  sleep 0.3

  start_lock 1
  [[ $(lock) == "b false" ]] || fail "P1: a plain lock ran with the lock screen off"
  leave 4242
  sleep 1
  reached "session lock requested" 1 && fail "P1: locked for another user"
  leave "$(id -u)"
  wait_for "P1: Leaving did not lock with the lock screen off" reached "session is locked" 1
  sleep 0.5
  verifying 1 && fail "P1: the face reader listens for somebody who is leaving"
  come 4242
  come "$(id -u)"
  wait_for "P1: face verify did not start" verifying 1
  gaze Finish sssb verify-match usable usable true
  wait_for "P1: a face match did not unlock" reached "session unlocked" 1
  kill "$lockpid"; wait "$lockpid" 2> /dev/null || true
  echo "P1 pass: Leaving locks with the lock screen off, for its own user only"

  sed -i "s/^enabled = false$/enabled = true/" "$HOME/.config/andromeda/shell/config.toml"
  start_lock 2
  [[ $(lock) == "b true" ]] || fail "P2: Lock refused"
  wait_for "P2: the session did not lock" reached "session is locked" 2
  sleep 0.5
  wtype a
  wait_for "P2: a key did not unlock within the grace period" reached "session unlocked" 2
  sleep 0.5
  lock > /dev/null
  wait_for "P2: the session did not lock again" reached "session is locked" 3
  leave "$(id -u)"
  sleep 0.5
  wtype a
  sleep 1
  reached "session unlocked" 3 && fail "P2: a key unlocked a session that another user took the screen from"
  echo "P2 pass: a switch ends the passwordless moment"

  : > "$OUT/calls.txt"
  come 4242
  come "$(id -u)"
  wait_for "P3: the face reader does not listen for somebody who came back" verifying 1
  : > "$OUT/calls.txt"
  come 4242
  released() { grep -q "^Release" "$OUT/calls.txt"; }
  wait_for "P3: the face reader goes on for somebody who left" released
  gaze Finish sssb verify-match usable usable true || true
  sleep 1
  reached "session unlocked" 3 && fail "P3: a face opened the session of somebody who is not at the screen"
  : > "$OUT/calls.txt"
  come "$(id -u)"
  wait_for "P3: the face reader does not listen for somebody who is back" verifying 1
  gaze Finish sssb verify-match usable usable true
  wait_for "P3: a face match did not unlock" reached "session unlocked" 3
  echo "P3 pass: the readers follow who is at the screen"

  "$ANDROMEDA" output-destroy HEADLESS-1 > /dev/null
  sleep 0.5
  leave "$(id -u)"
  wait_for "P4: the session without an output did not lock" reached "session is locked" 4
  frames=$(count "lock frame output=HEADLESS-1")
  "$ANDROMEDA" output-create HEADLESS-1 > /dev/null
  wait_for "P4: the lock screen did not draw on the output that came back" \
    reached "lock frame output=HEADLESS-1" "$((frames + 1))"
  come "$(id -u)"
  : > "$OUT/calls.txt"
  come 4242
  come "$(id -u)"
  wait_for "P4: the face reader does not listen for somebody who is back" verifying 1
  gaze Finish sssb verify-match usable usable true
  wait_for "P4: a face match did not unlock" reached "session unlocked" 4
  echo "P4 pass: a session without an output locks"
  echo PASS
'
