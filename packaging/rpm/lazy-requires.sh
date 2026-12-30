#!/usr/bin/env bash
# RPM fileattr generator: emits libfoo.so.N()(64bit) for dlopen'd libraries listed in lazy-sonames.txt.
# Usage: packaging/rpm/lazy-requires.sh BUILD_ROOT < file-list
set -euo pipefail
build_root=$1
here=$(cd "$(dirname "$0")/../.." && pwd)
declare -A seen=()
while IFS= read -r file; do
  [[ -f $file ]] || continue
  while IFS= read -r soname; do
    [[ -n $soname && -z ${seen[$soname]:-} ]] || continue
    seen[$soname]=1
    printf '%s()(64bit)\n' "$soname"
  done < <("$here/tools/lazy-sonames.sh" "$build_root" "$file")
done
