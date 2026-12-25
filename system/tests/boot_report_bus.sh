#!/usr/bin/env bash
# andromeda-system on a private bus, with a journalctl of its own: a boot that ended without a shutdown leaves a report
# with its driver lines at the next start; a proper stop, a shutdown the journal shows, this boot's own note and a boot
# whose sleep never ended leave none.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
BIN=${ANDROMEDA_SYSTEM:-$ROOT/system/target/debug/andromeda-system}
OUT=$(mktemp -d /var/tmp/boot-report.XXXXXX)
PIDS=()
cleanup() {
  for pid in "${PIDS[@]}"; do kill -9 "$pid" 2>/dev/null || true; done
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

mkdir -p "$OUT/bin"
cat >"$OUT/bin/journalctl" <<'EOF'
#!/bin/sh
case "$*" in
*short-unix*) cat "$JOURNAL/last" ;;
*-k*) cat "$JOURNAL/kernel" ;;
esac
EOF
chmod +x "$OUT/bin/journalctl"
export JOURNAL=$OUT
echo '1700003600.500000 pc wpa_supplicant[1]: associated with HomeNetwork' >"$OUT/last"
cat >"$OUT/kernel" <<'EOF'
2023-11-14T23:12:50+0000 pc kernel: EXT4-fs (sda2): mounted filesystem
2023-11-14T23:13:20+0000 pc kernel: amdgpu 0000:03:00.0: [drm] *ERROR* ring gfx_0.0.0 timeout
EOF

STATE=$OUT/state; NOTE=$STATE/boot-running
BOOT=$(tr -d - </proc/sys/kernel/random/boot_id); EARLIER=0123456789abcdef0123456789abcdef
start() {
  PATH=$OUT/bin:$PATH STATE_DIRECTORY=$STATE ANDROMEDA_SYSTEM_TEST=1 "$BIN" >"$OUT/daemon.log" 2>&1 & DAEMON=$!
  PIDS+=("$DAEMON")
  until_ok busctl --address="$DBUS_SYSTEM_BUS_ADDRESS" status org.andromeda.System1
  until_ok grep -q "^$BOOT " "$NOTE"
}
stop() { kill "$DAEMON"; wait "$DAEMON" || true; }
reports() { find "$STATE/crashes" -name 'boot-*-power-off.txt' 2>/dev/null | wc -l; }

mkdir -p "$STATE"
start
stop
[[ ! -e $NOTE ]] || fail "a proper stop leaves the note"

# Killed, as an out-of-memory kill does, and started again in the same boot.
start
kill -9 "$DAEMON"
start
stop
[[ $(reports) == 0 ]] || fail "a restart in one boot gave a report"

echo "$EARLIER 1700000000" >"$NOTE"
start
until_ok test -e "$STATE/crashes/boot-20231114T231320Z-power-off.txt"
stop
REPORT=$(cat "$STATE"/crashes/boot-*-power-off.txt)
grep -qx 'message: the PC restarted or lost power without a shutdown' <<<"$REPORT" || fail "report text: $REPORT"
grep -q 'ring gfx_0.0.0 timeout' <<<"$REPORT" || fail "no driver line: $REPORT"
! grep -qE 'HomeNetwork|EXT4|pc kernel' <<<"$REPORT" || fail "private lines: $REPORT"

rm "$STATE"/crashes/boot-*
echo "$EARLIER 1700000000" >"$NOTE"
echo '1700003600.500000 pc systemd-journald[1]: Journal stopped' >"$OUT/last"
start
stop
[[ $(reports) == 0 ]] || fail "a proper shutdown gave a report"

echo '1700003600.500000 pc kernel: PM: suspend entry (s2idle)' >"$OUT/last"
echo "$EARLIER 1700000000" >"$NOTE"
echo "$EARLIER 1700003600" >"$STATE/sleep-pending"
start
stop
[[ $(reports) == 0 ]] || fail "a sleep that never ended gave a second report"
echo ok
