#!/usr/bin/env bash
# Lists sonames from lazy-sonames.txt under BUILD_ROOT that appear in TARGET (file or directory).
#   tools/lazy-sonames.sh BUILD_ROOT TARGET
set -euo pipefail
build_root=$1 target=$2
sonames=$(find "$build_root" -name lazy-sonames.txt -exec cat {} + 2> /dev/null | sort -u)
for soname in $sonames; do
  grep -rqaF "$soname" "$target" 2> /dev/null && printf '%s\n' "$soname"
done
