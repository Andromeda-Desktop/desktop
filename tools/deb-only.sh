#!/usr/bin/env bash
# Keeps the debs of the named packages and their debug packages in DIR and deletes the others: a unit release builds every
# package, and the ones of the other units are empty. Debian names a debug package *-dbgsym_*.deb, Ubuntu *.ddeb.
#   tools/deb-only.sh DIR PACKAGE...
set -euo pipefail
dir=$1
shift
for deb in "$dir"/*.deb "$dir"/*.ddeb; do
  [[ -e $deb ]] || continue
  name=${deb##*/}
  name=${name%%_*}
  [[ " $* " == *" ${name%-dbgsym} "* ]] || rm -- "$deb"
done
