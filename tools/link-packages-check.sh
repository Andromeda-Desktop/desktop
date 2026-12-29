#!/usr/bin/env bash
# Link's packages come from another repository's release and get this one's signature: fails when one in DIR is, by what
# is inside and not by its file name, another package than Link's two. (Nothing here proves who built them.)
#   tools/link-packages-check.sh DIR      DIR holds *.pkg.tar.zst or *.deb
set -euo pipefail
dir=$1 seen=0
shopt -s nullglob
for file in "$dir"/*.pkg.tar.zst "$dir"/*.deb; do
  # Every .PKGINFO: pacman takes the last name of all that it reads.
  case $file in
    *.deb) names=$(dpkg-deb -f "$file" Package) ;;
    *) names=$(bsdtar -xOf "$file" .PKGINFO | sed -n 's/^[[:space:]]*pkgname[[:space:]]*=[[:space:]]*//p') ;;
  esac
  if [[ -z $names ]] || grep -qvxE 'andromeda-link(-window)?' <<< "$names"; then
    echo "::error::${file##*/} from the Link release is the package ${names//$'\n'/, }" >&2
    exit 1
  fi
  seen=1
done
((seen)) || { echo "::error::no Link package in $dir" >&2; exit 1; }
