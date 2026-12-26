#!/usr/bin/env bash
# The compositor's lock, sleep hold and login screen checks (compositor/tests/harness/checks), on the binaries the E2E
# scripts use, so that e2e.yml can run them.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
exec bash "$ROOT/compositor/tests/harness/check.sh" "$ROOT/compositor/build-debug/andromeda" \
  session_lock sleep_hold dsk_shell_relock dsk_shell_locked dsk_shell_v2_client lock_capture settings_chord_locked \
  suspended_locked session/greeter_mode session/restart_lock session/resume_lock -v
