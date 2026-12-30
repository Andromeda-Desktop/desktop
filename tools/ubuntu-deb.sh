#!/usr/bin/env bash
# Usage: [DEB_VERSION=x.y.z] [ANDROMEDA_APP=libdesk] [UBUNTU_DEB_CHECK=1] [UBUNTU_DEB_RUST_CACHE=1] tools/ubuntu-deb.sh [--clean | --trim-cache | --rust-cache-key] [ubuntu-version | debian-suite]
# UBUNTU_DEB_CHECK=1 (check-ubuntu): no debug info (debian/rules), so its ccache stays small.
# --trim-cache only trims the CI ccache to UBUNTU_DEB_CCACHE_SIZE (default 1.5G) and gives the caches back to the
# user: a CI step runs it under always(), so a cancelled build saves no untrimmed cache.
# --rust-cache-key builds the image if needed and prints key= for tools/rust-cache.sh.
# Builds the Ubuntu or Debian (a suite name, e.g. testing) .deb packages (debian/) from the working tree in a container, then installs them with apt to
# prove their dependencies resolve. Incremental: the copied tree, the meson build dirs and the cargo target dir stay
# in the output dir, so a rerun compiles only what changed. --clean builds from nothing (CI, releases).
# Output in ~/.cache/andromeda-ubuntu/deb-<version>/ (tmpfs /tmp is too small): the debs, build.log, install.log.
set -euo pipefail
CLEAN=0
TRIM=0
RUST_KEY=0
if [[ ${1:-} == --clean ]]; then
  CLEAN=1
  shift
elif [[ ${1:-} == --trim-cache ]]; then
  TRIM=1
  shift
elif [[ ${1:-} == --rust-cache-key ]]; then
  RUST_KEY=1
  shift
fi
VERSION=${1:-26.04}
[[ $VERSION == [0-9]* ]] && BASE=ubuntu:$VERSION || BASE=debian:$VERSION
# CI pulls the copy that mirror-images.yml keeps, so a Docker Hub outage cannot fail it.
[[ -z ${CI:-} ]] || BASE=ghcr.io/andromeda-desktop/desktop-ci/$BASE
ROOT=$(cd "$(dirname "$0")/.." && pwd)
OUT=${XDG_CACHE_HOME:-$HOME/.cache}/andromeda-ubuntu/deb-$VERSION
NAME=${BASE##*/}
IMAGE=andromeda-deb:${NAME/:/-}
# ccache and the CI rust target cache live beside OUT, so --clean keeps them.
CCACHE=$(dirname "$OUT")/ccache-deb-$VERSION
RUST_CACHE=$(dirname "$OUT")/rust-deb-$VERSION
# In CI the repo's caches share 10 GiB: no limit while building (a trim mid-build would drop entries this build has
# not reached yet), then a trim to UBUNTU_DEB_CCACHE_SIZE after it, least recently used first.
[[ -z ${CI:-} ]] || ((TRIM || RUST_KEY)) || { mkdir -p "$CCACHE" && echo 'max_size = 0' > "$CCACHE/ccache.conf"; }
# Crate downloads persist across runs, so a build needs the network only for new crates.
CARGO_CACHE=$(dirname "$OUT")/cargo-deb-$VERSION
build_image() {
  # The build dependencies from debian/control live in an image layer: docker reuses it until control changes.
  local ctx=$OUT/image
  mkdir -p "$ctx"
  cp "$ROOT/debian/control" "$ctx/control"
  docker build --progress=plain -t "$IMAGE" -f - "$ctx" << DOCKER
FROM $BASE
ENV DEBIAN_FRONTEND=noninteractive
RUN apt-get -o Acquire::Retries=5 update && apt-get install -y -qq --no-install-recommends devscripts equivs ca-certificates
COPY control /tmp/control
RUN apt-get -o Acquire::Retries=5 update && mk-build-deps -i -r -t "apt-get -y -qq --no-install-recommends" /tmp/control
RUN apt-get install -y -qq --no-install-recommends ccache
# The Rust of debian/rules, for the cargo fetch before the build.
ENV PATH=/usr/lib/rust-1.97/bin:\$PATH
DOCKER
}
trim_cache() {
  [[ -z ${CI:-} ]] || ! docker image inspect "$IMAGE" > /dev/null 2>&1 \
    || docker run --rm -v "$CCACHE:/ccache" -e CCACHE_DIR=/ccache "$IMAGE" ccache --max-size="${UBUNTU_DEB_CCACHE_SIZE:-1.5G}" --cleanup > /dev/null
  mkdir -p "$OUT" "$CCACHE" "$CARGO_CACHE"
  docker run --rm -v "$OUT:/o" -v "$CCACHE:/ccache" -v "$CARGO_CACHE:/cargo" "$BASE" chown -R "$(id -u):$(id -g)" /o /ccache /cargo
  if [[ -d $RUST_CACHE ]]; then
    docker run --rm -v "$RUST_CACHE:/rust" "$BASE" chown -R "$(id -u):$(id -g)" /rust
  fi
}
if ((TRIM)); then
  trim_cache
  exit 0
fi
if ((RUST_KEY)); then
  # Build logs go to stderr so callers can append stdout directly to GITHUB_OUTPUT.
  build_image >&2
  rules_env=$(grep -E '^export (DEB_|PATH)' "$ROOT/debian/rules" || true)
  maint=$(sed -n 's/^export DEB_BUILD_MAINT_OPTIONS[[:space:]]*=[[:space:]]*//p' "$ROOT/debian/rules" | head -n1)
  flags=$(docker run --rm "$IMAGE" sh -eu -c '
    rustc --version --verbose
    DEB_BUILD_MAINT_OPTIONS=$1 dpkg-buildflags
    printf "%s\n" "CARGO_HOME=/cargo" "workspace=/o/src" "ANDROMEDA_CORE=1" \
      "CARGO_PROFILE_RELEASE_DEBUG=2" "CARGO_PROFILE_RELEASE_STRIP=none" "system_features=apt" "$2"
  ' _ "$maint" "$rules_env")
  printf '%s\n' "$flags" | "$ROOT/tools/rust-cache.sh" key "deb-$VERSION" "$ROOT"
  exit 0
fi
mkdir -p "$CARGO_CACHE"
mkdir -p "$OUT" "$CCACHE"
# The container writes as root: clear through it.
if [[ $CLEAN == 1 ]]; then
  docker run --rm -v "$OUT:/o" "$BASE" sh -c 'rm -rf /o/*'
else
  docker run --rm -v "$OUT:/o" "$BASE" sh -c 'rm -f /o/*.deb /o/*.ddeb /o/*.buildinfo /o/*.changes'
fi
mkdir -p "$OUT/src/pkg"
# Tracked and new files without the Link submodule (Link ships its own deb) or pkg/ build output. rsync skips
# unchanged files, so their timestamps stay and ninja does not rebuild them. A file the last copy had and the tree
# no longer has is deleted, or it shadows the file that replaced it; build output is in neither list and stays.
git -C "$ROOT" ls-files -co --exclude-standard -z | grep -zv -e '^link/' -e '^pkg/' | sort -z > "$OUT/files.new"
[[ ! -f $OUT/files ]] || comm -z -23 "$OUT/files" "$OUT/files.new" | (cd "$OUT/src" && xargs -0r rm -f --)
rsync -a --from0 --files-from="$OUT/files.new" "$ROOT/" "$OUT/src/"
mv "$OUT/files.new" "$OUT/files"
source "$ROOT/tools/ubuntu-image.sh"
[[ -z ${UBUNTU_DEB_CHECK:-} ]] || take_libghostty "$OUT/src" "$CCACHE"
rsync -a "$ROOT/pkg/PKGBUILD" "$ROOT/pkg/deb-build.sh" "$OUT/src/pkg/"
# A release sets DEB_VERSION from its tag, so apt upgrades between releases. Any other build stands for the next core
# release: it sorts below that release and above what debian/control excludes with (<< that release~).
DEB=${DEB_VERSION:-$("$ROOT/tools/unit-version.sh" core next)~git0}
sed -i "1s/([^)]*)/($DEB)/" "$OUT/src/debian/changelog"
if [[ -n ${DEB_VERSION:-} ]]; then
  # `andromeda --version` and the log's start line report the release, not the source tree's placeholder.
  printf '%s\n' "$DEB_VERSION" > "$OUT/src/compositor/VERSION"
fi
# The copy has no .git, so the build cannot describe its own commit.
git -C "$ROOT" describe --tags --always --dirty=-dirty --abbrev=12 > "$OUT/src/compositor/REVISION"

build_image

# Packages from our apt repo that the distro lacks (tools/deb-xwayland-satellite.sh).
mkdir -p "$OUT/extra"
cp "$(dirname "$OUT")/xwayland-satellite-$VERSION"/*.deb "$OUT/extra/" 2> /dev/null || true
# ANDROMEDA_ONLY="shell" (a unit release): only those units' debs stay, are installed and get published; the PKGBUILD
# names them, a deb being its package name without -git.
ONLY_DEBS=
[[ -z ${ANDROMEDA_ONLY:-} ]] ||
  ONLY_DEBS=$(cd "$ROOT/pkg" && ANDROMEDA_ONLY="$ANDROMEDA_ONLY" bash -c 'source PKGBUILD > /dev/null; echo "${pkgname[@]%-git}"')
LINK_REPO=https://github.com/Andromeda-Desktop/desktop/releases/latest/download
[[ $VERSION == [0-9]* ]] || LINK_REPO=https://github.com/Andromeda-Desktop/desktop/releases/download/debian
rust_mounts=()
if [[ -n ${UBUNTU_DEB_RUST_CACHE:-} && -z ${UBUNTU_DEB_CHECK:-} ]]; then
  for d in build-cargo system greetd; do
    "$ROOT/tools/rust-cache.sh" check "$RUST_CACHE/$d"
    mkdir -p "$RUST_CACHE/$d"
  done
  rust_mounts=(
    -v "$RUST_CACHE/build-cargo:/o/src/debian/build/build-cargo"
    -v "$RUST_CACHE/system:/o/src/system/target"
    -v "$RUST_CACHE/greetd:/o/src/debian/build/greetd/target"
  )
fi
status=0
# -nc: no pre-clean, so debian/build (meson dirs) and system/target (cargo) survive; dh_prep still clears each
# package's staging dir before the install step.
# Host network: on the default bridge, DNS inside the container failed mid-build in three runs.
docker run --rm --network host --cpus "${UBUNTU_BUILD_CPUS:-6}" -v "$OUT:/o" -v "$CCACHE:/ccache" -v "$CARGO_CACHE:/cargo" "${rust_mounts[@]}" -e CCACHE_DIR=/ccache -e CCACHE_BASEDIR=/o/src -e CCACHE_NOHASHDIR=1 -e CARGO_HOME=/cargo -e CARGO_NET_RETRY=10 -e DEB_CHECK="${UBUNTU_DEB_CHECK:-}" -e ANDROMEDA_APP="${ANDROMEDA_APP:-}" -e ANDROMEDA_CORE="${ANDROMEDA_CORE:-}" -e ANDROMEDA_ONLY="${ANDROMEDA_ONLY:-}" -e ONLY_DEBS="$ONLY_DEBS" -e ANDROMEDA_VERSION="${DEB_VERSION:-}" -e LINK_REPO="$LINK_REPO" -w /o/src "$IMAGE" bash -c '
  # A kept build stamp would make dh skip the build step, and cargo with it. A kept debian/files lists the
  # artifacts of the last build, and dpkg-genchanges fails when their version differs.
  rm -f debian/debhelper-build-stamp debian/files
  set -o pipefail
  # Fetch every crate before the build, with retries: a DNS drop mid-build failed two runs.
  for lock in $(find . -name Cargo.lock -not -path "*/target/*" -not -path "./debian/*"); do
    for try in 1 2 3; do cargo fetch --locked --manifest-path "$(dirname "$lock")/Cargo.toml" > /dev/null 2>> /o/fetch.log && break
      [ $try = 3 ] && { echo "cargo fetch failed: $lock" | tee -a /o/build.log; exit 11; }; sleep 5; done
  done
  # The stats count this build only: how many compiles the cache served, and its size at the end.
  ccache --zero-stats > /dev/null
  dpkg-buildpackage -b -nc -us -uc 2>&1 | tee /o/build.log
  built=$?
  echo "ccache:"
  ccache --show-stats --verbose | tee /o/ccache-stats.log
  [ "$built" = 0 ] || exit 11
  # A unit release: the other debs are empty.
  [ -z "$ONLY_DEBS" ] || tools/deb-only.sh /o $ONLY_DEBS || exit 11
  # andromeda-link comes from the Link release, not this source; install every other package. An app build installs
  # only its release unit: the other debs are empty. What an app needs from the core (andromeda-preview) and a unit from
  # another one (the greeter needs andromeda-greetd) comes from the published apt repo of this base.
  [ -z "$ANDROMEDA_APP$ONLY_DEBS" ] || echo "deb [signed-by=/o/src/andromeda-release.asc] $LINK_REPO ./" > /etc/apt/sources.list.d/andromeda.list
  apt-get -o Acquire::Retries=5 update
  if [ -n "$ANDROMEDA_APP" ]; then
    debs=$(ls /o/andromeda-"$ANDROMEDA_APP"_*.deb 2> /dev/null)
    [ "$ANDROMEDA_APP" != libdesk ] || debs="$debs $(ls /o/andromeda-kit_*.deb /o/andromeda-files_*.deb /o/andromeda-terminal_*.deb /o/andromeda-player_*.deb /o/andromeda-viewer_*.deb /o/andromeda-calculator_*.deb /o/andromeda-time_*.deb /o/andromeda-store_*.deb /o/andromeda-editor_*.deb /o/andromeda-notes_*.deb /o/andromeda-markup_*.deb /o/andromeda-wallpaper_*.deb)"
  else
    debs=$(ls /o/*.deb /o/extra/*.deb 2> /dev/null | grep -v "/andromeda_\|/andromeda-dbgsym_")
    # The shell needs andromeda-markup, which needs libdesk: their empty debs of this build stand in for the real ones,
    # which release.yml builds beside the core. Its gate checks the dependency against the merged repository.
    [ -z "$ANDROMEDA_CORE" ] || debs=$(echo "$debs" | grep -v "/andromeda-\(files\|player\|viewer\|calculator\|editor\|time\|store\|notes\|wallpaper\|terminal\)_")
  fi
  apt-get install -y -qq $debs 2>&1 | tee /o/install.log || exit 12
' || status=$?
trim_cache
[[ -z ${UBUNTU_DEB_CHECK:-} ]] || keep_libghostty "$OUT/src" "$CCACHE"
case $status in
  0) echo "PASS: $(ls "$OUT"/*.deb | wc -l) debs built and installed" ;;
  11) echo "FAIL build: $(tail -n 3 "$OUT/build.log")" ;;
  12) echo "FAIL install: $(tail -n 3 "$OUT/install.log")" ;;
  *) echo "FAIL: container exit $status" ;;
esac
exit "$status"
