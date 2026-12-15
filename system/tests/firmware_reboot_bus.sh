#!/usr/bin/env bash
# Disposable login1 and PolicyKit fixtures only. No request reaches the installed system bus.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
BIN=${ANDROMEDA_SYSTEM:-$ROOT/system/target/debug/andromeda-system}
work=$(mktemp -d)
pids=()
trap 'for pid in "${pids[@]}"; do kill "$pid" 2>/dev/null || true; done' EXIT
fail() { echo "FAIL: $*" >&2; echo "logs: $work" >&2; exit 1; }
wait_ready() {
    for _ in $(seq 100); do
        [[ -s "$1" ]] && grep -q ready "$1" && return 0
        sleep .05
    done
    fail "$1 not ready"
}
[[ "$EUID" != 0 ]] || fail "this test must run as a regular user"
dbus-daemon --session --nofork --print-address >"$work/bus" & pids+=("$!")
for _ in $(seq 100); do
    [[ -s "$work/bus" ]] && break
    sleep .05
done
export DBUS_SYSTEM_BUS_ADDRESS
DBUS_SYSTEM_BUS_ADDRESS=$(cat "$work/bus")
[[ "$DBUS_SYSTEM_BUS_ADDRESS" == unix:* ]] || fail "no disposable system bus"
export DBUS_SESSION_BUS_ADDRESS="$DBUS_SYSTEM_BUS_ADDRESS"
export MOCK_LOGIN1_FIRMWARE_CASE="$work/case"
export ANDROMEDA_SYSTEM_FAKE_WIFI="$work/fake-wifi"
: > "$ANDROMEDA_SYSTEM_FAKE_WIFI"
: > "$work/inhibitors"
: > "$work/deny"
python3 "$ROOT/system/tests/mock_login1.py" "$work/login.log" "$work/inhibitors" >"$work/login.ready" 2>&1 & pids+=("$!")
python3 "$ROOT/system/tests/mock_polkit.py" "$work/polkit.log" "$work/deny" >"$work/authority.ready" 2>&1 & pids+=("$!")
wait_ready "$work/login.ready"
wait_ready "$work/authority.ready"
(
    export STATE_DIRECTORY="$work"
    export ANDROMEDA_SYSTEM_TEST=1
    exec "$BIN"
) >"$work/daemon.log" 2>&1 & pids+=("$!")
bus=(busctl --address="$DBUS_SYSTEM_BUS_ADDRESS" --timeout=4s call org.andromeda.System1 /org/andromeda/System1/Login org.andromeda.System1.Login)
for _ in $(seq 100); do
    if "${bus[@]}" CanPower s reboot-to-firmware-setup >"$work/ready"; then
        break
    fi
    sleep .05
done
grep -q 's "yes"' "$work/ready" || fail "System1 never saw firmware capability"
power() { "${bus[@]}" Power sbb reboot-to-firmware-setup true "${1:-false}"; }
reset_case() {
    : >"$work/login.log"
    : >"$work/polkit.log"
    : >"$work/deny"
    : >"$work/inhibitors"
    printf '%s' "${1:-false}" >"$work/case.flag"
    printf '%s' "${2:-accept}" >"$work/case.reply"
    printf '%s' "yes" >"$work/case.capability"
    printf '%s' "available" >"$work/case.read"
}
expect_calls() {
    [[ "$(cat "$work/login.log")" == "$1" ]] || fail "unexpected logind calls: $(cat "$work/login.log")"
}
deny() {
    if power "${1:-false}" >"$work/last-response" 2>&1; then
        fail "reboot succeeded in refusal fixture"
    fi
}
for action in org.freedesktop.login1.set-reboot-to-firmware-setup org.freedesktop.login1.reboot-multiple-sessions; do
    reset_case
    echo "$action" >"$work/deny"
    deny
    expect_calls ""
    grep -qx "$action" "$work/polkit.log" || fail "$action was not checked"
done
reset_case
echo "shutdown block 12345" >"$work/inhibitors"
deny
expect_calls ""
reset_case
deny true
expect_calls ""
reset_case
echo na >"$work/case.capability"
deny
expect_calls ""
reset_case
echo unavailable >"$work/case.read"
deny
expect_calls ""

reset_case false accept
power
expect_calls $'SetRebootToFirmwareSetup True\nRebootWithFlags 1'
[[ "$(cat "$work/case.flag")" == true ]] || fail "accepted reboot did not keep flag"
reset_case false reject
deny
expect_calls $'SetRebootToFirmwareSetup True\nRebootWithFlags 1\nSetRebootToFirmwareSetup False'
[[ "$(cat "$work/case.flag")" == false ]] || fail "rejected reboot left flag armed"
reset_case true reject
deny
expect_calls "RebootWithFlags 1"
[[ "$(cat "$work/case.flag")" == true ]] || fail "overwrote pre-existing firmware setup"
reset_case false unknown
deny
expect_calls $'SetRebootToFirmwareSetup True\nRebootWithFlags 1'
grep -q 'Could not confirm' "$work/last-response" || fail "ambiguous result was not reported"
reset_case false restore-failed
deny
expect_calls $'SetRebootToFirmwareSetup True\nRebootWithFlags 1\nSetRebootToFirmwareSetup False'
grep -q 'could not be cleared' "$work/last-response" || fail "restore failure was not reported"
reset_case false shutdown
deny
expect_calls $'SetRebootToFirmwareSetup True\nRebootWithFlags 1'
grep -q 'shutdown state is not clear' "$work/last-response" || fail "pending shutdown was not preserved"
printf 'firmware reboot: all private System1/login1 cases passed\n'
