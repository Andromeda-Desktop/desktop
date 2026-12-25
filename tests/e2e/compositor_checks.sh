#!/usr/bin/env bash
# Throwaway: compositor harness checks on GitHub.
set -uo pipefail
cd "$(dirname "$0")/../../compositor"
meson compile -C build-debug andromeda harness-clients > /tmp/hc.log 2>&1 || { tail -30 /tmp/hc.log; exit 1; }
bash tests/harness/check.sh ./build-debug/andromeda render/ overview/ 643_ 637_ -j 3 2>&1 | tail -c 60000
rc=${PIPESTATUS[0]}
echo "CHECKS EXIT $rc"
exit 1
