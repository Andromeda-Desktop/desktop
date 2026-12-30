#!/usr/bin/env bash
# Builds the model packages the desktop depends on (pkg/<folder>/PKGBUILD) into OUT. They have versions of their own and
# change almost never: one that RELEASE, a repository release, already has is left alone, so its users never download it
# again, and a new version goes out with the desktop release that needs it. Without RELEASE one that OUT has is left alone.
#   tools/model-packages.sh arch|apt OUT [RELEASE]
# Env with RELEASE: GH_TOKEN, GITHUB_REPOSITORY.
set -euo pipefail
kind=$1 out=$(realpath "$2") release=${3:-}
here=$(cd "$(dirname "$(realpath "$0")")/.." && pwd)

models=$(python3 "$here/tools/app_definition.py" model-units)
for folder in $models; do
  pkgbuild=$here/pkg/$folder/PKGBUILD
  case $kind in
    arch) file=$(source "$pkgbuild" && echo "$pkgname-$pkgver-$pkgrel-any.pkg.tar.zst") ;;
    apt) file=$(source "$pkgbuild" && echo "${pkgname}_$pkgver-${pkgrel}_all.deb") ;;
    *) echo "usage: $0 arch|apt OUT [RELEASE]" >&2; exit 1 ;;
  esac
  if [[ -n $release ]]; then
    # The debian release may not exist yet; then nothing is there.
    there=$(gh release view "$release" -R "${GITHUB_REPOSITORY:?}" --json assets --jq '.assets[].name' || true)
  else
    there=$(ls "$out")
  fi
  if grep -qxF "$file" <<< "$there"; then
    echo "model-packages: $file is there"
    continue
  fi
  if [[ $kind == arch ]]; then
    work=$(mktemp -d /var/tmp/model-packages.XXXX)
    (cd "$here/pkg/$folder" && PKGDEST=$out SRCDEST=$work BUILDDIR=$work makepkg --force --nodeps) || { rm -rf "$work"; exit 1; }
    rm -rf "$work"
  else
    "$here/pkg/model-deb.sh" "$here/pkg/$folder" "$out"
  fi
  [[ -f $out/$file ]] || { echo "model-packages: $file was not built" >&2; exit 1; }
done
