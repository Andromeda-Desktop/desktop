#!/bin/sh
# Sets lazy:Depends for each package: the packages of the libraries its files open with dlopen on first use
# (core/lazy_library.h). dpkg-shlibdeps sees only linked libraries; tools/lazy-sonames.sh reads lazy-sonames.txt.
set -eu
for pkg in $(dh_listpackages); do
  deps=
  for soname in $("./tools/lazy-sonames.sh" . "debian/$pkg/usr"); do
    path=$(ldconfig -p | awk -v s="$soname" '$1 == s { print $NF; exit }')
    [ -n "$path" ] || { echo "lazy-depends: $soname is not installed" >&2; exit 1; }
    owner=$(dpkg -S "$(readlink -f "$path")" | head -n 1 | cut -d: -f1)
    deps="$deps, $owner"
  done
  [ -z "$deps" ] || echo "lazy:Depends=${deps#, }" >> "debian/$pkg.substvars"
done
