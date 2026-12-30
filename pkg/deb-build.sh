#!/usr/bin/env bash
# Usage (from debian/rules, at the source root): pkg/deb-build.sh build|install
set -euo pipefail
exec "$(dirname "$0")/pkg-build.sh" deb "$@"
