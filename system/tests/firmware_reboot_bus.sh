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
start_login() {
    : >"$work/login.ready"
    python3 "$ROOT/system/tests/mock_login1.py" "$work/login.log" "$work/inhibitors" >"$work/login.ready" 2>&1 &
    login_pid=$!
    pids+=("$login_pid")
    wait_ready "$work/login.ready"
}
start_login
python3 "$ROOT/system/tests/mock_polkit.py" "$work/polkit.log" "$work/deny" >"$work/authority.ready" 2>&1 & pids+=("$!")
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
    : >"$work/case.attempted"
    printf '%s' "${1:-false}" >"$work/case.flag"
    printf '%s' "${2:-accept}" >"$work/case.reply"
    printf '%s' "yes" >"$work/case.capability"
    printf '%s' "available" >"$work/case.read"
}
expect_calls() {
    # System1's independent startup sleep-delay inhibitor can appear after an early reset.
    local actual
    actual=$(sed '/^Inhibit sleep delay andromeda-system$/d' "$work/login.log")
    if [[ "$actual" != "$1" ]]; then
        printf 'Expected: %s\nActual: %s\n' "$1" "$actual" >&2
        for file in "$work/case.read" "$work/case.reply" "$work/last-response" "$work/login.ready" "$work/daemon.log"; do
            printf '%s:\n' "$file" >&2
            if [[ -f "$file" ]]; then tail -20 "$file" >&2; fi
        done
        fail "firmware fixture calls differed"
    fi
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

# CanPower and AuthorizePower answer what Power would, and neither changes anything.
reset_case
"${bus[@]}" CanPower s reboot-to-firmware-setup | grep -q 's "yes"' || fail "CanPower refused an allowed firmware reboot"
"${bus[@]}" AuthorizePower sb reboot-to-firmware-setup true || fail "AuthorizePower refused an allowed firmware reboot"
expect_calls ""
reset_case
echo "shutdown block 12345" >"$work/inhibitors"
"${bus[@]}" CanPower s reboot-to-firmware-setup | grep -q 's "no"' || fail "CanPower ignored a block inhibitor"
if "${bus[@]}" AuthorizePower sb reboot-to-firmware-setup true >"$work/last-response" 2>&1; then
    fail "AuthorizePower ignored a block inhibitor"
fi
expect_calls ""
for action in org.freedesktop.login1.set-reboot-to-firmware-setup org.freedesktop.login1.reboot-multiple-sessions; do
    reset_case
    echo "$action" >"$work/deny"
    if "${bus[@]}" AuthorizePower sb reboot-to-firmware-setup true >"$work/last-response" 2>&1; then
        fail "AuthorizePower succeeded without $action"
    fi
    expect_calls ""
done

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
for response in unknown generic timed-out; do
    reset_case false "$response"
    deny
    expect_calls $'SetRebootToFirmwareSetup True\nRebootWithFlags 1'
    grep -q 'Could not confirm' "$work/last-response" || fail "$response result was not reported"
done
reset_case false restore-failed
deny
expect_calls $'SetRebootToFirmwareSetup True\nRebootWithFlags 1\nSetRebootToFirmwareSetup False'
grep -q 'could not be cleared' "$work/last-response" || fail "restore failure was not reported"
for response in shutdown scheduled scheduled-unknown; do
    reset_case false "$response"
    deny
    expect_calls $'SetRebootToFirmwareSetup True\nRebootWithFlags 1'
    grep -q 'shutdown state is not clear' "$work/last-response" || fail "$response state was not preserved"
done

reset_case
echo owner-before-arm >"$work/case.read"
deny
expect_calls ""
[[ "$(cat "$work/case.flag")" == false ]] || fail "a daemon that lost ownership still received a mutation"
kill "$login_pid"
wait "$login_pid" || true
reset_case false owner-at-rollback
start_login
deny
expect_calls $'SetRebootToFirmwareSetup True\nRebootWithFlags 1'
[[ "$(cat "$work/case.flag")" == true ]] || fail "rollback wrote to a daemon after it lost ownership"
grep -q 'shutdown state is not clear' "$work/last-response" || fail "rollback ownership loss wasn't reported"
printf 'firmware reboot: all private System1/login1 cases passed\n'
