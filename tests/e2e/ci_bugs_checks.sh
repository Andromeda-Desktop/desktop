#!/usr/bin/env bash
# Only on this test branch: the compositor checks that the joined fixes touch, on GitHub.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
bash "$ROOT/compositor/tests/harness/check.sh" "$ROOT/compositor/build-debug/andromeda" \
  drag/ input/pointer_modifiers input/typing_language input/keyboard protocol/xwayland xwayland protocol/session_lock \
  session/restart_lock -v -j 4
