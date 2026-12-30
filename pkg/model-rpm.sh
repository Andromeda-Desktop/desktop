#!/usr/bin/env bash
# Builds the RPM package of a model package from the same PKGBUILD source as pkg/model-deb.sh.
# Usage: pkg/model-rpm.sh <folder of the PKGBUILD> [out dir]. Uses files in $SRCDEST when present, else fetches.
set -euo pipefail
here=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
folder=$(realpath "${1:?the folder of the PKGBUILD}")
out=$(realpath "${2:-.}")
source "$folder/PKGBUILD"
work=$(mktemp -d /var/tmp/model-rpm.XXXX)
trap 'rm -rf "$work"' EXIT
srcdir=$work/src
pkgdir=$work/stage/$pkgname
mkdir -p "$srcdir" "$pkgdir" "$work/presets" "$work/build" "$work/rpms" \
  "$work/rpmbuild"/{BUILD,BUILDROOT,RPMS,SOURCES,SPECS,SRPMS}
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
model_license=${license[0]}
for ((i = 1; i < ${#license[@]}; i++)); do
  model_license+=" AND ${license[i]}"
done
rpmbuild -bb \
  --define "_topdir $work/rpmbuild" \
  --define "_builddir $work/build" \
  --define "_rpmdir $work/rpms" \
  --define "model_name $pkgname" \
  --define "model_ver $pkgver" \
  --define "model_rel $pkgrel" \
  --define "model_summary $_summary" \
  --define "model_desc $pkgdesc." \
  --define "model_url $url" \
  --define "model_license $model_license" \
  --define "model_stage $work/stage" \
  --define "model_presets $work/presets" \
  --define "model_stage_script $here/../packaging/rpm/stage-files.sh" \
  "$here/../packaging/rpm/andromeda-model.spec"
file=$pkgname-$pkgver-$pkgrel.noarch.rpm
cp "$work/rpms/noarch/$file" "$out/$file"
