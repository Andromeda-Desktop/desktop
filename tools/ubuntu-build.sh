#!/usr/bin/env bash
# Usage: tools/ubuntu-build.sh [ubuntu-version] [file...]
# Builds the tree from git HEAD in a clean Ubuntu container (default 26.04), the portability proof for testers.
# Extra file arguments are copied over HEAD, so an uncommitted fix can be tried. Logs: ~/.cache/andromeda-ubuntu/build-<version>/ (tmpfs /tmp is too small).
set -euo pipefail
VERSION=${1:-26.04}
shift || true
ROOT=$(cd "$(dirname "$0")/.." && pwd)
OUT=${XDG_CACHE_HOME:-$HOME/.cache}/andromeda-ubuntu/build-$VERSION
IMAGE=andromeda-build:ubuntu-$VERSION
mkdir -p "$OUT"
rm -rf "$OUT/src"
CACHE=$OUT/cache
mkdir -p "$OUT/src" "$CACHE/ccache" "$CACHE/cargo" "$CACHE/target"
# Cargo rebuilds what is newer than its last output. An archive carries the commit's date, which can be older than a cache
# that another branch left, and cargo would then link that branch's code: -m dates every file now.
git -C "$ROOT" archive HEAD | tar -x -m -C "$OUT/src"
for f in "$@"; do
  mkdir -p "$OUT/src/$(dirname "$f")"
  cp "$ROOT/$f" "$OUT/src/$f"
done
BASE=ubuntu:$VERSION
# CI pulls the copy that mirror-images.yml keeps, so a Docker Hub outage cannot fail it.
[[ -z ${CI:-} ]] || BASE=ghcr.io/andromeda-desktop/desktop-ci/$BASE

source "$ROOT/tools/ubuntu-image.sh"
make_image andromeda-build "$VERSION" <<EOF
FROM $BASE
ENV DEBIAN_FRONTEND=noninteractive
RUN apt-get -o Acquire::Retries=5 update && apt-get install -y -qq --no-install-recommends \
  build-essential ccache g++ glslang-tools rust-clippy libvulkan-dev liblcms2-dev meson ninja-build pkgconf cmake git ca-certificates curl python3 just cargo rustc cargo-1.97 rustc-1.97 \
  libwayland-dev wayland-protocols libxkbcommon-dev libinput-dev libeis-dev libei-dev libpixman-1-dev libdrm-dev \
  libdisplay-info-dev libgbm-dev libegl-dev libgles-dev libepoxy-dev libudev-dev libsystemd-dev libseat-dev \
  hwdata libliftoff-dev xwayland libxcb1-dev libxcb-ewmh-dev libxcb-icccm4-dev libxcb-render0-dev libxcb-shape0-dev \
  libxcb-composite0-dev libxcb-res0-dev libxcb-xfixes0-dev libxcb-dri3-dev libxcb-present-dev libxcb-shm0-dev libxcb-xinput-dev libxcb-errors-dev libxcb-render-util0-dev libjemalloc-dev \
  libcairo2-dev libpango1.0-dev libfreetype-dev libfontconfig-dev libharfbuzz-dev librsvg2-dev libglib2.0-dev \
  libgtk-4-dev libsdbus-c++-dev libpipewire-0.3-dev libwireplumber-0.5-dev libgstreamer1.0-dev \
  libgstreamer-plugins-base1.0-dev libavcodec-dev libavfilter-dev libavformat-dev libavutil-dev libswresample-dev libcurl4-gnutls-dev libstb-dev libical-dev libjxl-dev \
  libqalculate-dev libqrencode-dev libsodium-dev libzxing-dev libwebp-dev libxml2-dev libcups2-dev libmd4c-dev \
  libmpv-dev nlohmann-json3-dev libpolkit-agent-1-dev libpolkit-gobject-1-dev libpoppler-glib-dev libqpdf-dev libgnutls28-dev libsndfile1-dev \
  libsqlite3-dev libtomlplusplus-dev libcrypt-dev libglycin-2-dev libpam0g-dev \
  libalpm-dev libdbus-1-dev libssl-dev libtree-sitter-dev libflatpak-dev mold
EOF
# UBUNTU_IMAGE_ONLY=1: only the image, for tools/ubuntu-e2e.sh (the e2e workflow).
[ -z "${UBUNTU_IMAGE_ONLY:-}" ] || exit 0

# UBUNTU_BUILD_LINKER=mold (CI): meson links with it (CC_LD, CXX_LD); the default is the compiler's ld.
ld_env=()
[ -z "${UBUNTU_BUILD_LINKER:-}" ] || ld_env=(-e "CC_LD=$UBUNTU_BUILD_LINKER" -e "CXX_LD=$UBUNTU_BUILD_LINKER")
# UBUNTU_BUILD_DEBUG_INFO=0 (CI): no debug info in C, C++ or Rust (-g0 after meson's -g). Same code and checks, but the
# objects, and the compiler cache that keeps them, are a fraction of the size.
[ "${UBUNTU_BUILD_DEBUG_INFO:-1}" != 0 ] || ld_env+=(-e CFLAGS=-g0 -e CXXFLAGS=-g0 -e CARGO_PROFILE_DEV_DEBUG=0)
ccache_run() {
  docker run --rm --user "$(id -u):$(id -g)" -v "$CACHE/ccache:/ccache" -e CCACHE_DIR=/ccache "$IMAGE" ccache "$@"
}
# The stats count this build only: how many compiles the cache served, and its size at the end.
ccache_run --zero-stats > /dev/null || true

failed=0
run() {
  local name=$1
  shift
  if docker run --rm --user "$(id -u):$(id -g)" -e HOME=/tmp --cpus "${UBUNTU_BUILD_CPUS:-6}" -v "$OUT/src:/src" -w /src \
    -v "$CACHE/ccache:/ccache" -e CCACHE_DIR=/ccache -e CCACHE_BASEDIR=/src -e CCACHE_NOHASHDIR=1 -e CCACHE_SLOPPINESS=pch_defines,time_macros,include_file_mtime,include_file_ctime -v "$CACHE/cargo:/tmp/.cargo" -v "$CACHE/target:/target" -e CARGO_TARGET_DIR=/target -e CARGO_INCREMENTAL=0 "${ld_env[@]}" "$IMAGE" bash -c "$*" 2>&1 | tee "$OUT/$name.log"; then
    echo "PASS $name"
  else
    failed=1
    echo "FAIL $name: $(grep -m1 -E 'ERROR|error:|Dependency .* not found' "$OUT/$name.log" || tail -n1 "$OUT/$name.log")"
  fi
}

# Each project builds in its own build/: that makes the paths to a shared library the same from every app, so without
# debug info ccache compiles andromeda-ui once and serves it to the others.
run compositor "meson setup --prefix=/usr -Dtests=disabled --force-fallback-for=wlroots-0.20,libliftoff -Dwlroots:libliftoff=enabled -Dlibliftoff:default_library=static -Dlibliftoff:werror=false compositor/build compositor && ninja -C compositor/build"
run shell "meson setup --prefix=/usr shell/build shell && ninja -C shell/build"
run portal "meson setup --prefix=/usr portal/build portal && ninja -C portal/build"
# Files and Terminal link andromeda-term's libghostty-vt prefix; Ubuntu has no zig 0.17, the script fetches the pinned one.
# The zig build takes minutes: a prefix kept from the last build is reused while its stamp (version, features,
# patches) matches, and the script rebuilds it when not. It is kept beside the cargo output, which CI caches.
[ ! -f "$CACHE/target/libghostty-vt/.version" ] || cp -a "$CACHE/target/libghostty-vt" "$OUT/src/andromeda-term/"
run libghostty tools/build-libghostty.sh
[ ! -f "$OUT/src/andromeda-term/libghostty-vt/.version" ] ||
  { rm -rf "$CACHE/target/libghostty-vt" && cp -a "$OUT/src/andromeda-term/libghostty-vt" "$CACHE/target/"; }
for app in files viewer player calculator editor time store notes markup wallpaper terminal; do
  run "app-$app" "meson setup --prefix=/usr apps/$app/build apps/$app && ninja -C apps/$app/build"
done
for proj in andromeda-preview indexer; do
  run "$proj" "meson setup --prefix=/usr $proj/build $proj && ninja -C $proj/build"
done
# rten needs a newer Rust than the 1.93 of Ubuntu 26.04 (debian/rules).
run system "export PATH=/usr/lib/rust-1.97/bin:\$PATH; cd system && cargo build --release --offline 2>/dev/null || cargo build --release"
echo "ccache:"
ccache_run --show-stats --verbose || true
ccache_misses "$IMAGE" "$CACHE/ccache" > "$OUT/ccache-misses"
echo "kept for the next build: $(du -sh "$CACHE/ccache" "$CACHE/target" "$CACHE/cargo" 2> /dev/null | tr '\n\t' '  ')"
exit "$failed"
