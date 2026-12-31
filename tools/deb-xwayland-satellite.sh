#!/usr/bin/env bash
# Usage: [DEB_VERSION=x.y.z] tools/deb-xwayland-satellite.sh [ubuntu-version | debian-suite]
# Builds xwayland-satellite (X11 apps for the compositor; MPL-2.0) as a .deb for our apt repo: Ubuntu and Debian do not ship it.
# The tag matches the Arch package. Output: ~/.cache/andromeda-ubuntu/xwayland-satellite-<version>/ (the deb and build.log).
set -euo pipefail
VERSION=${1:-26.04}
[[ $VERSION == [0-9]* ]] && BASE=ubuntu:$VERSION || BASE=debian:$VERSION
# CI pulls the copy that mirror-images.yml keeps, so a Docker Hub outage cannot fail it.
[[ -z ${CI:-} ]] || BASE=ghcr.io/andromeda-desktop/desktop-ci/$BASE
TAG=v0.8.3
# Each release builds it anew, and the apt repository keeps the bytes of a published version: the release is in it.
DEB=${TAG#v}-1andromeda1${DEB_VERSION:+.$DEB_VERSION}
ROOT=$(cd "$(dirname "$0")/.." && pwd)
name=$(python3 "$ROOT/tools/app_definition.py" packages deb xwayland-satellite)
runtime=$(python3 "$ROOT/tools/app_definition.py" runtime deb xwayland-satellite)
OUT=${XDG_CACHE_HOME:-$HOME/.cache}/andromeda-ubuntu/xwayland-satellite-$VERSION
mkdir -p "$OUT"
docker run --rm -v "$OUT:/o" "$BASE" sh -c 'rm -rf /o/*'
status=0
# UBUNTU_DEB_CHECK=1 (check-ubuntu): the deb of this script and this week is kept in the compiler cache that the check
# saves. A release builds its own.
KEPT=
[[ -z ${UBUNTU_DEB_CHECK:-} || -n ${DEB_VERSION:-} ]] ||
  KEPT=$(dirname "$OUT")/ccache-deb-$VERSION/xwayland-satellite/$(date -u +%G.%V)-$(cat "$0" "$ROOT/tools/rust-notices.py" "$ROOT/packaging/units/xwayland-satellite.toml" | sha256sum | cut -c 1-16)
if [[ -n $KEPT && -d $KEPT ]]; then
  cp "$KEPT"/*.deb "$OUT/"
  echo "PASS (kept): $(ls "$OUT"/*.deb)"
  exit 0
fi
docker run --rm --cpus "${UBUNTU_BUILD_CPUS:-6}" -v "$OUT:/o" -v "$ROOT:/desktop:ro" -e "PACKAGE=$name" -e "RUNTIME=$runtime" -e "DEB=$DEB" "$BASE" bash -c '
  set -e
  export DEBIAN_FRONTEND=noninteractive
  apt-get update -qq
  apt-get install -y -qq --no-install-recommends ca-certificates git cargo rustc python3 pkgconf clang libclang-dev \
    libxcb1-dev libxcb-cursor-dev > /dev/null
  git clone -q --depth 1 --branch '"$TAG"' https://github.com/Supreeeme/xwayland-satellite /b
  cd /b
  cargo build --release --locked
  d=/pkg
  install -Dm755 target/release/xwayland-satellite $d/usr/bin/xwayland-satellite
  install -Dm644 LICENSE $d/usr/share/doc/xwayland-satellite/copyright
  mkdir -p $d/usr/share/licenses/xwayland-satellite $d/DEBIAN
  python3 /desktop/tools/rust-notices.py $d/usr/share/licenses/xwayland-satellite/rust-crates.txt Cargo.toml
  cat > $d/DEBIAN/control <<CONTROL
Package: $PACKAGE
Version: $DEB
Architecture: amd64
Maintainer: sitish <sitish@akintechnologies.com>
Depends: libc6, libgcc-s1, libxcb1, libxcb-cursor0${RUNTIME:+, $RUNTIME}
Homepage: https://github.com/Supreeeme/xwayland-satellite
Description: Xwayland outside the Wayland compositor
 Runs X11 applications on the Andromeda compositor.
CONTROL
  dpkg-deb --root-owner-group -b $d "/o/${PACKAGE}_${DEB}_amd64.deb"
' > "$OUT/build.log" 2>&1 || status=$?
docker run --rm -v "$OUT:/o" "$BASE" chown -R "$(id -u):$(id -g)" /o
if [[ $status -eq 0 ]]; then
  echo "PASS: $(ls "$OUT"/*.deb)"
  if [[ -n $KEPT ]]; then
    rm -rf "${KEPT%/*}"
    mkdir -p "$KEPT"
    cp "$OUT"/*.deb "$KEPT/"
  fi
else
  echo "FAIL: $(tail -n 3 "$OUT/build.log")"
fi
exit "$status"
