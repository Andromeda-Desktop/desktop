#!/usr/bin/env bash
# Link's and droiduin's packages come from another repository's release and get this one's signature: fails when one in
# DIR is, by what is inside and not by its file name, another package than NAME. (Nothing here proves who built them.)
#   tools/link-packages-check.sh DIR [NAME...]      DIR holds *.pkg.tar.zst or *.deb; without NAME, Link's two
set -euo pipefail
dir=$1 seen=0
shift
(($#)) || set -- andromeda-link andromeda-link-window
shopt -s nullglob
for file in "$dir"/*.pkg.tar.zst "$dir"/*.deb; do
  # Every .PKGINFO: pacman takes the last name of all that it reads.
  case $file in
    *.deb) names=$(dpkg-deb -f "$file" Package) ;;
    *) names=$(bsdtar -xOf "$file" .PKGINFO | sed -n 's/^[[:space:]]*pkgname[[:space:]]*=[[:space:]]*//p') ;;
  esac
  if [[ -z $names ]] || grep -qvxF "$(printf '%s\n' "$@")" <<< "$names"; then
    echo "::error::${file##*/} is the package ${names//$'\n'/, }, not $*" >&2
    exit 1
  fi
  seen=1
done
((seen)) || { echo "::error::no package of $* in $dir" >&2; exit 1; }
