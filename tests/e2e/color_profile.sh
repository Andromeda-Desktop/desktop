#!/usr/bin/env bash
# The compositor's check that a display's color profile corrects what the display gets and nothing else
# (compositor/tests/harness/checks/output/color_profile.sh), on the binaries the E2E scripts use.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
exec bash "$ROOT/compositor/tests/harness/check.sh" "$ROOT/compositor/build-debug/andromeda" output/color_profile -v
