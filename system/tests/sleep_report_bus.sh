#!/usr/bin/env bash
# andromeda-system with mock_login1.py on a private bus: a sleep leaves a note that its end removes; a note of an
# earlier boot gives a report and Power.SleepFault, a note of this boot gives neither.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
BIN=${ANDROMEDA_SYSTEM:-$ROOT/system/target/debug/andromeda-system}
OUT=$(mktemp -d /var/tmp/sleep-report.XXXXXX)
PIDS=()
cleanup() {
  for pid in "${PIDS[@]}"; do kill "$pid" 2>/dev/null || true; done
  wait 2>/dev/null || true
  rm -rf "$OUT"
}
trap cleanup EXIT
fail() { echo "FAIL: $*" >&2; cat "$OUT/daemon.log" >&2; exit 1; }
until_ok() {
  for _ in $(seq 50); do
    "$@" >/dev/null 2>&1 && return 0
    read -rt 0.1 <> <(:) || true
  done
  fail "never true: $*"
}

dbus-daemon --session --nofork --print-address=3 3>"$OUT/addr" & PIDS+=($!)
until_ok grep -q unix: "$OUT/addr"
export DBUS_SYSTEM_BUS_ADDRESS
DBUS_SYSTEM_BUS_ADDRESS=$(head -n1 "$OUT/addr")
B=(busctl --address="$DBUS_SYSTEM_BUS_ADDRESS")
: >"$OUT/inhibitors"
python3 "$ROOT/system/tests/mock_login1.py" "$OUT/login1.log" "$OUT/inhibitors" >"$OUT/login1.out" 2>&1 & PIDS+=($!)
until_ok "${B[@]}" status org.freedesktop.login1

STATE=$OUT/state; NOTE=$STATE/sleep-pending
start() {
  STATE_DIRECTORY=$STATE ANDROMEDA_SYSTEM_TEST=1 "$BIN" >"$OUT/daemon.log" 2>&1 & DAEMON=$!
  PIDS+=("$DAEMON")
  until_ok "${B[@]}" status org.andromeda.System1
}
stop() { kill "$DAEMON"; wait "$DAEMON" || true; }
fault() {
  "${B[@]}" get-property org.andromeda.System1 /org/andromeda/System1/Power org.andromeda.System1.Power SleepFault
}
sleeps() { "${B[@]}" call org.freedesktop.login1 /org/freedesktop/login1 test.Login1 Sleep b "$1"; }
reports() { find "$STATE/crashes" -name 'sleep-*-unfinished.txt' 2>/dev/null | wc -l; }

mkdir -p "$STATE"
start
until_ok grep -q 'andromeda-system$' "$OUT/login1.log"
sleeps true
until_ok test -s "$NOTE"
sleeps false
until_ok test ! -e "$NOTE"

# A daemon that restarts in the same boot, after it missed the end.
stop
echo "$(tr -d - </proc/sys/kernel/random/boot_id) 1700000000" >"$NOTE"
start
until_ok test ! -e "$NOTE"
[[ $(fault) == '(tss) 0 "" ""' ]] || fail "a note of this boot gave a fault: $(fault)"

stop
echo "0123456789abcdef0123456789abcdef 1700000000" >"$NOTE"
start
until_ok eval 'fault | grep -q "\"unfinished\" \"\"$"'
[[ $(reports) == 1 ]] || fail "$(reports) reports of one unfinished sleep"
grep -qx 'message: the sleep that began 2023-11-14T22:13:20Z never ended' "$STATE"/crashes/sleep-*.txt || fail "report text"
[[ ! -e $NOTE ]] || fail "the reported note is still there"
echo ok
