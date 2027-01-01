#!/usr/bin/env bash
# The compositor's lock, sleep hold and login screen checks (compositor/tests/harness/checks), on the binaries the E2E
# scripts use, so that e2e.yml can run them.
set -euo pipefail
# sleep_hold_bus skips without a user bus, and the container has none: run on a private one.
[[ -n ${SESSION_CHECKS_BUS:-} ]] || SESSION_CHECKS_BUS=1 exec dbus-run-session -- bash "$0"
bus=${DBUS_SESSION_BUS_ADDRESS#unix:path=}
export ANDROMEDA_TEST_USER_BUS=${bus%%,*}
[[ -S $ANDROMEDA_TEST_USER_BUS ]] || { echo "FAIL: no bus socket in '$DBUS_SESSION_BUS_ADDRESS'"; exit 1; }
# Some checks name their clients relative to compositor/.
cd "$(dirname "$0")/../../compositor"
exec bash tests/harness/check.sh build-debug/andromeda \
  session_lock sleep_hold dsk_shell_relock dsk_shell_locked dsk_shell_v2_client lock_capture settings_chord_locked \
  suspended_locked session/greeter_mode session/login_picture_planes session/restart_lock session/resume_lock -v
