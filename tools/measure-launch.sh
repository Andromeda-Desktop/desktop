#!/usr/bin/env bash
# Launch-time baseline (docs/performance.md): shell start, launcher open and app start, in a headless Andromeda with
# a private HOME and bus. Results: $OUT/results.txt. Env: ANDROMEDA, NOCTALIA (absolute paths), RUNS, APPS.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
ANDROMEDA=${ANDROMEDA:-$ROOT/compositor/build-live/andromeda}
NOCTALIA=${NOCTALIA:-$ROOT/build/subprojects/shell/andromeda-shell}
OUT=${OUT:-/tmp/measure-launch}
source "$ROOT/tests/e2e/lib.sh"
mkdir -p "$OUT"
boot_headless 1
run env ANDROMEDA="$ANDROMEDA" NOCTALIA="$NOCTALIA" OUT="$OUT" RUNS="${RUNS:-5}" REOPEN_IDLE_S="${REOPEN_IDLE_S:-0}" SETTINGS="${SETTINGS:-0}" APPS="${APPS-foot gnome-calculator dolphin}" \
  DBUS_SESSION_BUS_ADDRESS="$BUS_ADDRESS" DBUS_SYSTEM_BUS_ADDRESS="$BUS_ADDRESS" \
  python3 -I "$ROOT/tools/measure-launch.py"
