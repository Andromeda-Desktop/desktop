#!/usr/bin/env bash
# The background warning fires once for a program that does what the shell already does, and its Stop action reaches
# systemd: copyq.service, a clipboard manager enabled from ~/.config. opencode.service, which the user set up too and
# which holds 2 GB in the fake cgroup tree (ANDROMEDA_CGROUP_ROOT), does its own work and gets no warning.
# `msg activity-check` must post exactly one finding, a second check none (state survives in
# ~/.local/state/.../activity.json), and the notification's "stop-disable" action must call StopUnit. Writes artifacts to $OUT
# (default ./artifacts/activity-warning), with settings.png: the Settings search for the Background Activity row.
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/activity-warning}
source "$(dirname "$0")/lib.sh"
boot_headless 1

CG=$RUNTIME/cgroup
export OC=$CG/user.slice/user-1000.slice/user@1000.service/app.slice/opencode.service
mkdir -p "$OC"
printf 'usage_usec 10000000\nuser_usec 1\nsystem_usec 1\n' > "$OC/cpu.stat"
printf 'anon %d\n' $((2048 * 1024 * 1024)) > "$OC/memory.stat"
printf 'some avg10=4.00 avg60=0.00 avg300=0.00 total=1\n' > "$OC/memory.pressure"
mkdir -p "$RUNTIME/home/.config/systemd/user"
: > "$RUNTIME/home/.config/systemd/user/opencode.service"
: > "$RUNTIME/home/.config/systemd/user/copyq.service"
COPYQ=${OC%/*}/copyq.service
mkdir -p "$COPYQ"
cp "$OC/cpu.stat" "$OC/memory.pressure" "$COPYQ/"
printf 'anon %d\n' $((20 * 1024 * 1024)) > "$COPYQ/memory.stat"

MOCK="$(cd "$(dirname "$0")" && pwd)/mock_systemd1.py"
export E2E="$(cd "$(dirname "$0")" && pwd)" POINTER=$ROOT/compositor/build-debug/tests/pointer-client
export ANDROMEDA_CGROUP_ROOT=$CG
BEFORE_NOCTALIA='python3 '"$MOCK"' "$OUT/calls.txt" > "$OUT/mock.log" 2>&1 &
  poll_for 5 grep -q ready "$OUT/mock.log" || true
  dbus-send --session --print-reply --dest=org.freedesktop.systemd1 /org/freedesktop/systemd1 \
    org.andromeda.MockSystemd.Start string:copyq.service string:app.slice > /dev/null'
: > "$OUT/calls.txt"
with_noctalia '
  findings() { grep -c "background finding:" "$OUT/noctalia.log" || true; }
  "$NOCTALIA" msg activity-check > /dev/null
  has_finding() { [[ $(findings) -ge 1 ]]; }
  poll_for 5 has_finding || true
  "$NOCTALIA" msg activity-check > /dev/null
  sleep 1 # real time: a second check would post within this second
  "$NOCTALIA" msg settings-open "search:background activity" > /dev/null
  sleep 1.5 # real time: the Settings window maps and paints
  grim "$OUT/settings.png"
  # Settings floats over tiled windows: it would take the clicks meant for Activity.
  "$ANDROMEDA" msg "window-close:$("$ANDROMEDA" windows --json | jq -r ".[] | select(.app_id == \"dev.andromeda.Settings\") | .id")" > /dev/null
  printf "%s 100000\n" $(( $(getconf _NPROCESSORS_ONLN) * 25000 )) > "$OC/cpu.max" # CPU limit 25 %
  echo max > "$OC/memory.high"
  "$NOCTALIA" msg activity-open opencode.service > /dev/null
  sleep 1.5 # real time: the Activity window maps and paints
  settle_shell # and the workspace has scrolled to it: the click takes its place
  grim "$OUT/activity-limit.png"
  bash "$E2E/activity_click.sh" "10 %" # the Limit picker, a real click
  poll_for 5 grep -q "^SetUnitProperties opencode.service True CPUQuotaPerSecUSec=$(( $(getconf _NPROCESSORS_ONLN) * 100000 )) " "$OUT/calls.txt" || true
  bash "$E2E/activity_click.sh" Pause
  poll_for 5 grep -qx "FreezeUnit opencode.service" "$OUT/calls.txt" || true
  echo "findings=$(findings)" > "$OUT/result.txt"
  [[ -s $HOME/.local/state/andromeda/shell/activity.json || -n $(find "$HOME/.local/state" -name activity.json 2>/dev/null) ]] \
    && echo "state=saved" >> "$OUT/result.txt"
  echo "action=$("$NOCTALIA" msg notification-action-latest stop-disable)" >> "$OUT/result.txt"
  poll_for 5 grep -q "^StopUnit copyq.service replace$" "$OUT/calls.txt" || true
'
cat "$OUT/result.txt"
grep "background finding:" "$OUT/noctalia.log" || true
grep -qx "findings=1" "$OUT/result.txt" || { echo "FAIL: want exactly one finding over two checks" >&2; exit 1; }
grep -q "background finding: copyq.service (duplicate" "$OUT/noctalia.log" || { echo "FAIL: copyq not flagged" >&2; exit 1; }
grep -qx "state=saved" "$OUT/result.txt" || { echo "FAIL: notified state not saved" >&2; exit 1; }
grep -qx "action=ok" "$OUT/result.txt" || { echo "FAIL: no stop action on the warning" >&2; exit 1; }
grep -qx "StopUnit copyq.service replace" "$OUT/calls.txt" || { echo "FAIL: Stop did not reach systemd" >&2; exit 1; }
grep -q "^SetUnitProperties opencode.service True CPUQuotaPerSecUSec=$(( $(getconf _NPROCESSORS_ONLN) * 100000 )) MemoryHigh=18446744073709551615$" "$OUT/calls.txt" \
  || { echo "FAIL: clicking CPU 10 % did not set CPUQuota: $(grep SetUnit "$OUT/calls.txt" || true)" >&2; exit 1; }
grep -qx "FreezeUnit opencode.service" "$OUT/calls.txt" || { echo "FAIL: clicking Pause did not freeze opencode" >&2; exit 1; }
echo "PASS: one warning, for copyq and not for opencode, none repeated, Stop reached systemd; the Limit and Pause clicks reached systemd; artifacts: $OUT"
