#!/usr/bin/env bash
# The compositor's check that a built-in screen turns with a 2-in-1 and that the rotation lock holds it
# (compositor/tests/harness/checks/output/auto_rotate.sh), on the binaries the E2E scripts use.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
exec bash "$ROOT/compositor/tests/harness/check.sh" "$ROOT/compositor/build-debug/andromeda" output/auto_rotate -v
