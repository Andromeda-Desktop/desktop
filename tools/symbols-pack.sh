#!/usr/bin/env bash
# Packs the debug packages of a release build in PKGDIR into OUTDIR/andromeda-symbols-TAG[-DISTRO]-x86_64.tar, an asset
# of the tag's release, and fails when a program in PKGDIR has no matching debug file in it (tools/symbols-check.py):
# without them a crash report from that release names no function and no line. tools/trace-report.py reads the tars.
#   tools/symbols-pack.sh TAG PKGDIR OUTDIR           an ANDROMEDA_SYMBOLS=1 makepkg build
#   tools/symbols-pack.sh TAG PKGDIR OUTDIR DISTRO    the debs of tools/ubuntu-deb.sh; DISTRO is ubuntu or debian
# Arch's debug packages leave PKGDIR: the package repository does not take them. Ubuntu names its own *.ddeb, which it
# does not take either; Debian's -dbgsym debs stay, for apt. A release without a program (power) has no debug files and
# gets no tar.
set -euo pipefail
tag=$1 pkgdir=$2 outdir=$3 distro=${4:-}
shopt -s nullglob
debug=("$pkgdir"/*-debug-*.pkg.tar.zst "$pkgdir"/*-dbgsym_*.ddeb "$pkgdir"/*-dbgsym_*.deb)
mkdir -p "$outdir"
if ((!${#debug[@]})); then
  "$(dirname "$0")/symbols-check.py" --no-programs "$pkgdir" && exit 0
  echo "::error::symbols: $pkgdir has no debug packages: $tag could never be traced; build with ANDROMEDA_SYMBOLS=1" >&2
  exit 1
fi
tar=$outdir/andromeda-symbols-$tag${distro:+-$distro}-x86_64.tar
tar -cf "$tar" -C "$pkgdir" "${debug[@]##*/}"
rm -f -- "$pkgdir"/*-debug-*.pkg.tar.zst "$pkgdir"/*-dbgsym_*.ddeb
"$(dirname "$0")/symbols-check.py" "$tar" "$pkgdir"
