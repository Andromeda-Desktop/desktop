#!/usr/bin/env bash
# The shell's work at rest and its frames and draw calls per scene, against tests/counts-limits.tsv (tests/counts.sh).
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/../.." && pwd -P)
exec "$ROOT/tests/counts.sh" --no-headers "$ROOT/build/subprojects/shell"
