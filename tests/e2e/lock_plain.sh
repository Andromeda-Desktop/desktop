#!/usr/bin/env bash
# A lock screen that keeps crashing opens plain (shell/src/shell/lockscreen/lock_recovery.h). The script plays systemd:
# it starts `andromeda-shell lock` again after each end and runs the unit's own ExecStopPost with systemd's words for it.
# U1: the unit counts crashes, and not a kill for memory or a compositor that went away; a clean end forgets them.
# P1: one crash while locked keeps the user's lock screen; the second opens the plain one, still locked.
# P2: a wrong password does not open it, the right one does; the PAM helper sees the user's own directories.
# P3: the shell says so once the session is unlocked, and LeavePlain brings the user's lock screen back.
# P4: a plain one that crashes twice more comes back without the graphics driver, and the right password opens it.
# P5: settings that stop the reader (a link that leads to itself, a file that never ends) do not keep it shut.
# P6: the user's settings files are as they were.
# The password parts need E2E_PASSWORD, the password of the user that runs this, and a PAM service andromeda-lock
# (tools/ubuntu-e2e.sh sets both up); without them they are left out. Writes lock.log, noctalia.log, andromeda.log and
# pictures to $OUT (default ./artifacts/lock-plain).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/lock-plain}
source "$(dirname "$0")/lib.sh"
rm -rf "$OUT"
boot_headless 1
CONFIG=$RUNTIME/home/.config/andromeda/shell
cat >> "$CONFIG/config.toml" << 'TOML'

[lockscreen]
face = true
face_on_request = false
owner_message = "Mine"
layout = "glance"
TOML
export UNIT=$ROOT/session/andromeda-lock.service

with_noctalia '
  fail() { echo "FAIL: $*" >&2; exit 1; }
  WAIT_S=15
  CRASHES=$XDG_RUNTIME_DIR/andromeda-lock-crashes
  after_stop=$(sed -n "s/^ExecStopPost=\/bin\/sh -c '\''\(.*\)'\''\$/\1/p" "$UNIT")
  [[ -n $after_stop ]] || fail "the unit has no ExecStopPost"
  stopped() { SERVICE_RESULT=$1 EXIT_STATUS=$2 /bin/sh -c "$after_stop"; }
  crashes() { if [[ -e $CRASHES ]]; then wc -l < "$CRASHES"; else echo 0; fi; }
  expect_crashes() { [[ $(crashes) == "$1" ]] || fail "$2: $(crashes) crashes, not $1"; }

  stopped signal SEGV; stopped core-dump ABRT; stopped exit-code 1; stopped watchdog ABRT; expect_crashes 4 "U1: crashes"
  stopped oom-kill KILL; stopped success 75; stopped timeout TERM; expect_crashes 4 "U1: no crash"
  stopped success 0; expect_crashes 0 "U1: a clean end"
  stopped signal SEGV; stopped success TERM; expect_crashes 0 "U1: a log out"
  echo "U1 pass: the unit counts crashes only"

  # As andromeda-lock.service: always again, and ExecStopPost before the next start.
  unit() {
    while [[ ! -e $OUT/stop ]]; do
      "$NOCTALIA" lock >> "$OUT/lock.log" 2>&1 &
      echo $! > "$OUT/lock.pid"
      code=0; wait $! || code=$?
      case $code in
        0) stopped success 0 ;;
        75) stopped success 75 ;;
        *) if ((code > 128)); then stopped signal "$code"; else stopped exit-code "$code"; fi ;;
      esac
      sleep 0.1
    done
  }
  lock1() { busctl --user "$@" 2> /dev/null; }
  served() { lock1 status org.andromeda.Lock1 > /dev/null; }
  plain() { [[ $(lock1 get-property org.andromeda.Lock1 /org/andromeda/Lock1 org.andromeda.Lock1 Plain) == "b $1" ]]; }
  starts() { (($(grep -c "lock process starting" "$OUT/lock.log" || true) >= $1)); }
  locked_times() { (($(grep -c "session is locked" "$OUT/andromeda.log" || true) >= $1)); }
  # The newest lock process, not the shell in its place, holds the lock.
  this_start() { tac "$OUT/lock.log" | sed "/lock process starting/q"; }
  process_locks() { served && [[ $(this_start) == *"session is locked"* ]]; }
  unlocked_times() { (($(grep -c "session unlocked" "$OUT/andromeda.log" || true) >= $1)); }
  crash() { local pid; pid=$(cat "$OUT/lock.pid"); kill -SEGV "$pid"; gone() { [[ $(cat "$OUT/lock.pid") != "$pid" ]]; }; wait_for "no new lock process" gone; wait_for "$1: the new lock process does not lock again" process_locks; }
  ask_lock() { lock1 call org.andromeda.Lock1 /org/andromeda/Lock1 org.andromeda.Lock1 Lock s user > /dev/null; }
  # Typing starts once the field takes keys: the picture of the lock screen has to be on the screen.
  settled() { "$ANDROMEDA" settle > /dev/null; sleep 0.5; }
  passwords=1
  [[ -n ${E2E_PASSWORD:-} && -r /etc/pam.d/andromeda-lock ]] || { passwords=0; echo "no E2E_PASSWORD: the passwords are not tried"; }
  before=$(cat "$HOME/.config/andromeda/shell/config.toml" | sha256sum)

  # A keyboard must exist before the lock surface maps, or the surface never receives keyboard focus.
  wtype -s 3600000 &
  sleep 0.3
  unit &
  wait_for "org.andromeda.Lock1 is not served" served
  plain false || fail "P1: plain at the first start"
  ask_lock
  wait_for "P1: did not lock" process_locks

  crash "P1, first crash"
  plain false || fail "P1: plain after one crash"
  crash "P1, second crash"
  plain true || fail "P1: not plain after two crashes"
  settled
  grim "$OUT/plain.png"
  ! unlocked_times 1 || fail "P1: a crash opened the session"
  ! grep -q "session lock requested" "$OUT/noctalia.log" || fail "P1: the shell showed a lock screen of its own"
  echo "P1 pass: the second crash opens the plain lock screen, and the session stays locked"

  if ((passwords)); then
    wtype "not-$E2E_PASSWORD"; wtype -k Return
    wait_for "P2: the wrong password was not checked" grep -q "authentication failed" "$OUT/lock.log"
    sleep 1
    ! unlocked_times 1 || fail "P2: a wrong password opened the session"
    wtype "$E2E_PASSWORD"; wtype -k Return
    wait_for "P2: the right password does not open it" unlocked_times 1
    echo "P2 pass: only the right password opens the plain lock screen"

    wait_for "P3: the shell does not say so" grep -q "the lock screen runs plain after crashes" "$OUT/noctalia.log"
    settle_shell
    grim "$OUT/notice.png"
    expect_crashes 2 "P3: the unlock of a plain one"
    lock1 call org.andromeda.Lock1 /org/andromeda/Lock1 org.andromeda.Lock1 LeavePlain > /dev/null || true
    wait_for "P3: LeavePlain does not start it again" starts 4
    echo "P3 pass: the notice brings the own lock screen back"
    wait_for "P3: Lock1 did not come back" served
    plain false || fail "P3: still plain after LeavePlain"
    expect_crashes 0 "P3: LeavePlain"
    ask_lock
    # This one crashes before the session is locked: the shell leaves the lock to the process that comes back.
    kill -SEGV "$(cat "$OUT/lock.pid")"
    wait_for "P3: the process does not lock after an early crash" process_locks
    crash P4
    plain true || fail "P4: not plain"
  fi
  [[ $(lock1 call org.andromeda.Lock1 /org/andromeda/Lock1 org.andromeda.Lock1 LeavePlain) == "b false" ]] ||
    fail "P3: LeavePlain while locked"

  crash "P4, plain"; crash "P4, plain"
  grep -q "without the graphics driver" "$OUT/lock.log" || fail "P4: four crashes: still with the graphics driver"
  settled
  grim "$OUT/bare.png"
  if ((passwords)); then
    wtype "$E2E_PASSWORD"; wtype -k Return
    wait_for "P4: the right password does not open it" unlocked_times 2
  fi
  echo "P4 pass: without the graphics driver it still locks"
  [[ $(cat "$HOME/.config/andromeda/shell/config.toml" | sha256sum) == "$before" ]] || fail "P6: the settings changed"

  ! grep -q "session lock requested" "$OUT/noctalia.log" || fail "the shell showed a lock screen of its own"

  touch "$OUT/stop"
  kill "$(cat "$OUT/lock.pid")"
  stopped_unit() { ! kill -0 "$(cat "$OUT/lock.pid")" 2> /dev/null; }
  wait_for "the lock process does not stop" stopped_unit
  if ((passwords)); then
    for case in loop endless; do
      rm -f "$HOME/.config/andromeda/shell/bad.toml"
      if [[ $case == loop ]]; then ln -s bad.toml "$HOME/.config/andromeda/shell/bad.toml"
      else mkfifo "$HOME/.config/andromeda/shell/bad.toml"; fi
      stopped signal SEGV; stopped signal SEGV
      "$NOCTALIA" lock > "$OUT/lock-$case.log" 2>&1 &
      pid=$!
      wait_for "P5 $case: Lock1 is not served" served
      plain true || fail "P5 $case: not plain"
      n=$(grep -c "session is locked" "$OUT/andromeda.log") u=$(grep -c "session unlocked" "$OUT/andromeda.log")
      ask_lock
      wait_for "P5 $case: did not lock" locked_times $((n + 1))
      settled
      wtype "$E2E_PASSWORD"; wtype -k Return
      wait_for "P5 $case: the right password does not open it" unlocked_times $((u + 1))
      kill "$pid"; wait "$pid" 2> /dev/null || true
      rm -f "$CRASHES"
    done
    echo "P5 pass: settings that cannot be read do not keep it shut"
  fi
  echo PASS
'
