#!/usr/bin/env bash
# Under greetd's hand-off the greeter session outlives a greeter that started a session, so the last frame stays until
# the desktop has the screen. A greeter that crashed started none: the session must end, because greetd then starts a
# new greeter. Staying is a login screen frozen for good, with no pointer.
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/greeter-mode-crash}
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
ANDROMEDA=${ANDROMEDA:-$ROOT/compositor/build-debug/andromeda}
RUNTIME=$(mktemp -d /tmp/dsk.XXXX)
trap 'kill $(jobs -p) 2>/dev/null || true; wait 2>/dev/null; rm -rf "$RUNTIME"' EXIT
rm -rf "$OUT"
mkdir -p "$OUT"
fail() { echo "FAIL: $*" >&2; exit 1; }
source "$ROOT/tests/e2e/wait.sh"

greeter_session() { # name, greeter command
  mkdir -p -m 700 "$RUNTIME/$1"
  env -u WAYLAND_DISPLAY -u DISPLAY XDG_RUNTIME_DIR="$RUNTIME/$1" WLR_BACKENDS=headless WLR_LIBINPUT_NO_DEVICES=1 \
    WLR_HEADLESS_OUTPUTS=1 GREETD_HANDOFF=1 "$ANDROMEDA" --greeter -s "$2" > "$OUT/$1.log" 2>&1 &
  session=$!
}
ended() { ! kill -0 "$session" 2> /dev/null; }

# shellcheck disable=SC2016 # the greeter's shell expands $$
greeter_session crashed 'kill -SEGV $$'
wait_for "the session of a crashed greeter did not end" ended
grep -q 'greeter: it failed or was killed' "$OUT/crashed.log" || fail "the crash of the greeter is not in the log"

greeter_session finished true
wait_for "the greeter did not finish" grep -q 'greeter: it ended' "$OUT/finished.log"
sleep 1
ended && fail "the session ended with the greeter: the console would show before the desktop"
echo "pass greeter_mode_crash"
