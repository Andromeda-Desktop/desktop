#!/usr/bin/env bash
# A windowless FileManager1 (or application service) owner must honor a first desktop Activate.
# Verify actual mapped windows, not just a successful D-Bus reply or an existing process.
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/files-service-activation}
source "$(dirname "$0")/lib.sh"
FILES=${FILES:-$ROOT/apps/files/build/andromeda-files}
POINTER=$ROOT/compositor/build-debug/tests/pointer-client
APP=dev.andromeda.Files
boot_headless 1
mkdir -p "$RUNTIME/home/Pictures"
fail() { echo "FAIL: $*"; exit 1; }
bus() { DBUS_SESSION_BUS_ADDRESS="$BUS_ADDRESS" gdbus call --session --timeout 5 "$@"; }
owner() {
  bus -d org.freedesktop.DBus -o /org/freedesktop/DBus -m org.freedesktop.DBus.GetNameOwner "$1" 2>/dev/null
}
activate() { bus -d "$APP" -o /dev/andromeda/Files -m org.freedesktop.Application.Activate '{}' >/dev/null; }
count_is() {
  run "$ANDROMEDA" windows --json | jq -e --arg app "$1" --argjson n "$2" \
    '[.. | objects | select(.app_id? == $app)] | length == $n' >/dev/null
}
focused() { run "$ANDROMEDA" focused-window | grep -q "$APP"; }
launch() { run env DBUS_SESSION_BUS_ADDRESS="$BUS_ADDRESS" timeout 10 "$FILES" "$@"; }
for mode in --service --gapplication-service; do
  LOG="$OUT/${mode#--}.log"
  # Files can restore tabs from the previous run. Give each Photos check a new, otherwise unopened folder.
  gallery="$RUNTIME/home/Pictures/${mode#--}"
  mkdir -p "$gallery"
  spawn env DBUS_SESSION_BUS_ADDRESS="$BUS_ADDRESS" ANDROMEDA_LOG_LEVEL=debug "$FILES" "$mode" >"$LOG" 2>&1
  pid=$!
  wait_for "$mode did not own FileManager1" owner org.freedesktop.FileManager1
  identity=$(owner "$APP")
  [[ $identity == "$(owner org.freedesktop.FileManager1)" ]] || fail "$mode not the same owner"
  # A second service start is not a desktop request, even when it loses the name race.
  launch --service
  bus -d "$APP" -o /dev/andromeda/Files -m org.freedesktop.DBus.Peer.Ping >/dev/null
  run "$ANDROMEDA" settle >/dev/null
  count_is "$APP" 0 || fail "$mode opened a window before a request"

  activate
  wait_for "$mode acknowledged Activate without mapping Files" count_is "$APP" 1
  wait_for "$mode did not focus Files" focused
  activate
  run "$ANDROMEDA" settle >/dev/null
  count_is "$APP" 1 || fail "$mode duplicated Files on repeat Activate"
  run "$POINTER" 1280 720 keyboard-only mod logo tap 16 mod none >/dev/null # Super+Q, not app.quit
  wait_for "$mode Super+Q did not close Files" count_is "$APP" 0
  wait_log 0 "hidden" || fail "$mode did not become hidden"
  launch
  wait_for "$mode forwarded launch did not reopen Files" count_is "$APP" 1
  wait_log 0 "shown" || fail "$mode did not leave Hidden"
  [[ $identity == "$(owner "$APP")" ]] || fail "$mode replaced the owner while hidden"

  launch --action=gallery "$gallery"
  wait_for "$mode Photos did not open" count_is dev.andromeda.Photos 1
  launch "$gallery"
  wait_for "$mode Files open reused the Photos window" count_is "$APP" 2
  count_is dev.andromeda.Photos 1 || fail "$mode Files displaced Photos"
  kill -TERM "$pid"
  wait "$pid"
  wait_for "$mode left Files mapped after exit" count_is "$APP" 0
  wait_for "$mode left Photos mapped after exit" count_is dev.andromeda.Photos 0
done
echo "pass files_service_activation"
