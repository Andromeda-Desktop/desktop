#!/usr/bin/env bash
# The Debian and Ubuntu package of andromeda-depth-model, from the PKGBUILD beside it.
# Usage: pkg/depth-model/deb.sh [out dir]. Uses the model file and LICENSE in $SRCDEST when they are there, else fetches.
set -euo pipefail
here=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
out=$(realpath "${1:-.}")
source "$here/PKGBUILD"
work=$(mktemp -d /var/tmp/depth-model.XXXX)
trap 'rm -rf "$work"' EXIT
srcdir=$work/src pkgdir=$work/pkg
mkdir -p "$srcdir" "$pkgdir/DEBIAN"
for i in "${!source[@]}"; do
  name=${source[i]%%::*}
  if [[ -f ${SRCDEST:-}/$name ]]; then
    cp "$SRCDEST/$name" "$srcdir/$name"
  else
    curl -fsSL -o "$srcdir/$name" "${source[i]#*::}"
  fi
  echo "${sha256sums[i]}  $srcdir/$name" | sha256sum --check --quiet
done
(cd "$srcdir" && package)
mv "$pkgdir/usr/share/licenses/$pkgname" "$work/doc"
rmdir "$pkgdir/usr/share/licenses"
install -Dm644 "$work/doc/LICENSE" "$pkgdir/usr/share/doc/$pkgname/copyright"
cat > "$pkgdir/DEBIAN/control" <<EOF
Package: $pkgname
Version: $pkgver-$pkgrel
Architecture: all
Section: x11
Priority: optional
Maintainer: $(sed -n 's/^Maintainer: //p' "$here/../../debian/control")
Homepage: $url
Description: Wallpaper depth model for the Andromeda desktop
 $pkgdesc.
EOF
dpkg-deb --root-owner-group --build "$pkgdir" "$out/${pkgname}_$pkgver-${pkgrel}_all.deb"
