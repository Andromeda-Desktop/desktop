#!/usr/bin/env bash
# Compile an external client against the installed tree, with no build-tree include path.
set -euo pipefail
installer=$(realpath "$1"); shift
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
export MESON_BUILD_ROOT="$tmp/build" MESON_INSTALL_DESTDIR_PREFIX="$tmp/stage"
root="$MESON_BUILD_ROOT/subprojects/andromeda-ui"
mkdir -p "$root/tokens" "$tmp/src/ui"
printf '%s\n' '#include "tokens/range.h"' > "$tmp/src/ui/slider.h"
printf '%s\n' '#define TOKEN_RANGE 1' > "$root/tokens/range.h"
printf '%s\n' '#define ROOT_RANGE 1' > "$root/range.h"
(cd "$MESON_BUILD_ROOT" && bash "$installer" include/andromeda-desk "$tmp/src" --generated "$root" \
  subprojects/andromeda-ui/range.h subprojects/andromeda-ui/tokens/range.h)
printf '%s\n' '#include "range.h"' '#include "ui/slider.h"' 'static_assert(ROOT_RANGE && TOKEN_RANGE);' |
  "$@" -std=c++17 -fsyntax-only -x c++ - -I"$tmp/stage/include/andromeda-desk"
