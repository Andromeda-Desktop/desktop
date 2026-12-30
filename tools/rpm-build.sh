#!/usr/bin/env bash
# Usage: [RPM_VERSION=x.y.z] [ANDROMEDA_APP=libdesk] [ANDROMEDA_CORE=1] [ANDROMEDA_ONLY="..."] [RPM_CHECK=1]
#   tools/rpm-build.sh [--clean | --trim-cache] fedora-45|tumbleweed
# Builds Fedora 45 or openSUSE Tumbleweed RPM packages from packaging/rpm/andromeda.spec in a cached container,
# then installs the results with dnf or zypper to prove dependencies resolve.
# Output in ~/.cache/andromeda-rpm/rpm-<target>/: rpms/, build.log, install.log.
set -euo pipefail
CLEAN=0
TRIM=0
if [[ ${1:-} == --clean ]]; then
  CLEAN=1
  shift
elif [[ ${1:-} == --trim-cache ]]; then
  TRIM=1
  shift
fi
TARGET=${1:-}
case $TARGET in
  fedora-45)
    BASE=fedora:45
    PKG_MGR=dnf
    ;;
  tumbleweed)
    BASE=registry.opensuse.org/opensuse/tumbleweed:latest
    PKG_MGR=zypper
    ;;
  *)
    echo "usage: $0 [--clean | --trim-cache] fedora-45|tumbleweed" >&2
    exit 2
    ;;
esac
[[ -z ${CI:-} ]] || BASE=ghcr.io/andromeda-desktop/desktop-ci/$BASE
ROOT=$(cd "$(dirname "$0")/.." && pwd)
OUT=${XDG_CACHE_HOME:-$HOME/.cache}/andromeda-rpm/rpm-$TARGET
IMAGE=andromeda-rpm:$TARGET
CCACHE=$(dirname "$OUT")/ccache-rpm-$TARGET
CARGO_CACHE=$(dirname "$OUT")/cargo-rpm-$TARGET
[[ -z ${CI:-} ]] || ((TRIM)) || { mkdir -p "$CCACHE" && echo 'max_size = 0' > "$CCACHE/ccache.conf"; }

trim_cache() {
  [[ -z ${CI:-} ]] || ! docker image inspect "$IMAGE" > /dev/null 2>&1 \
    || docker run --rm -v "$CCACHE:/ccache" -e CCACHE_DIR=/ccache "$IMAGE" ccache --max-size="${RPM_CCACHE_SIZE:-1.5G}" --cleanup > /dev/null
  mkdir -p "$OUT" "$CCACHE" "$CARGO_CACHE"
  docker run --rm -v "$OUT:/o" -v "$CCACHE:/ccache" -v "$CARGO_CACHE:/cargo" "$BASE" chown -R "$(id -u):$(id -g)" /o /ccache /cargo
}
if ((TRIM)); then
  trim_cache
  exit 0
fi

mkdir -p "$CARGO_CACHE" "$OUT" "$CCACHE"
if [[ $CLEAN == 1 ]]; then
  docker run --rm -v "$OUT:/o" "$BASE" sh -c 'rm -rf /o/*'
else
  docker run --rm -v "$OUT:/o" "$BASE" sh -c 'rm -rf /o/rpms'
fi

source "$ROOT/tools/pkg-sync.sh"
sync_tree "$ROOT" "$OUT" "$ROOT/pkg/PKGBUILD" "$ROOT/pkg/pkg-build.sh"
source "$ROOT/tools/ubuntu-image.sh"
[[ -z ${RPM_CHECK:-} ]] || take_libghostty "$OUT/src" "$CCACHE"
VER=${RPM_VERSION:-$("$ROOT/tools/unit-version.sh" core next)~git0}
LIBDESK_ABI=$("$ROOT/tools/libdesk-abi.sh" "$ROOT")
stamp_source "$ROOT" "$OUT" "${RPM_VERSION:-}"

CTX=$OUT/image
mkdir -p "$CTX"
cp "$ROOT/packaging/rpm/andromeda.spec" "$CTX/andromeda.spec"
if [[ $PKG_MGR == dnf ]]; then
  docker build --progress=plain -t "$IMAGE" -f - "$CTX" << DOCKER
FROM $BASE
COPY andromeda.spec /tmp/andromeda.spec
RUN dnf -y install --setopt=install_weak_deps=False 'dnf-command(builddep)' rpm-build ccache \
 && dnf -y builddep --setopt=install_weak_deps=False /tmp/andromeda.spec \
 && dnf clean all
DOCKER
else
  docker build --progress=plain -t "$IMAGE" -f - "$CTX" << DOCKER
FROM $BASE
COPY andromeda.spec /tmp/andromeda.spec
RUN zypper --non-interactive install --no-recommends rpm-build ccache \
 && mapfile_deps=\$(rpmspec -q --buildrequires --define "andromeda_version 0" /tmp/andromeda.spec) \
 && printf '%s\n' "\$mapfile_deps" | sed '/^$/d' | while IFS= read -r req; do echo "\$req"; done > /tmp/buildreqs \
 && xargs -d '\n' -r zypper --non-interactive install --no-recommends --capability < /tmp/buildreqs \
 && zypper clean --all
DOCKER
fi

status=0
docker run --rm --network host --cpus "${RPM_BUILD_CPUS:-6}" \
  -v "$OUT:/o" -v "$CCACHE:/ccache" -v "$CARGO_CACHE:/cargo" \
  -e CCACHE_DIR=/ccache -e CCACHE_BASEDIR=/o/src -e CCACHE_NOHASHDIR=1 \
  -e CARGO_HOME=/cargo -e CARGO_NET_RETRY=10 \
  -e PKG_MGR="$PKG_MGR" \
  -e VER="$VER" -e LIBDESK_ABI="$LIBDESK_ABI" \
  -e RPM_CHECK="${RPM_CHECK:-0}" \
  -e ANDROMEDA_CORE="${ANDROMEDA_CORE:-0}" \
  -e ANDROMEDA_APP="${ANDROMEDA_APP:-}" \
  -e ANDROMEDA_ONLY="${ANDROMEDA_ONLY:-}" \
  -e RPM_REPO_URL="${RPM_REPO_URL:-}" \
  -w /o/src "$IMAGE" bash -c '
  set -o pipefail
  for lock in $(find . -name Cargo.lock -not -path "*/target/*" -not -path "./rpmbuild/*"); do
    for try in 1 2 3; do cargo fetch --locked --manifest-path "$(dirname "$lock")/Cargo.toml" > /dev/null 2>> /o/fetch.log && break
      [ $try = 3 ] && { echo "cargo fetch failed: $lock" | tee -a /o/build.log; exit 11; }; sleep 5; done
  done
  ccache --zero-stats > /dev/null
  mkdir -p /o/rpmbuild/BUILD /o/rpms
  rpm_args=(
    --build-in-place -bb --noclean
    --define "_topdir /o/rpmbuild"
    --define "_builddir /o/rpmbuild/BUILD"
    --define "_rpmdir /o/rpms"
    --define "andromeda_src /o/src"
    --define "andromeda_version $VER"
    --define "libdesk_abi $LIBDESK_ABI"
    --define "andromeda_core $ANDROMEDA_CORE"
    --define "rpm_check $RPM_CHECK"
  )
  [ -z "$ANDROMEDA_APP" ] || rpm_args+=(--define "andromeda_app $ANDROMEDA_APP")
  [ -z "$ANDROMEDA_ONLY" ] || rpm_args+=(--define "andromeda_only $ANDROMEDA_ONLY")
  rpmbuild "${rpm_args[@]}" packaging/rpm/andromeda.spec 2>&1 | tee /o/build.log
  built=$?
  echo "ccache:"
  ccache --show-stats --verbose | tee /o/ccache-stats.log
  [ "$built" = 0 ] || exit 11

  mapfile -t rpms < <(find /o/rpms -name "*.rpm" \
    ! -name "*-debuginfo-*.rpm" \
    ! -name "*-debugsource-*.rpm" \
    ! -regex ".*/andromeda-[0-9].*\.rpm" | sort)
  [ "${#rpms[@]}" -gt 0 ] || { echo "no RPMs produced" | tee /o/install.log; exit 12; }
  if [ -n "$RPM_REPO_URL" ] && { [ -n "$ANDROMEDA_APP" ] || [ -n "$ANDROMEDA_ONLY" ] || [ "$ANDROMEDA_CORE" = 1 ]; }; then
    rpm --import /o/src/andromeda-release.asc
    if [ "$PKG_MGR" = dnf ]; then
      printf "[andromeda]\nname=Andromeda\nbaseurl=%s\nenabled=1\ngpgcheck=1\nrepo_gpgcheck=1\ngpgkey=file:///o/src/andromeda-release.asc\n" "$RPM_REPO_URL" > /etc/yum.repos.d/andromeda.repo
    else
      printf "[andromeda]\nname=Andromeda\nbaseurl=%s\nenabled=1\nautorefresh=1\ngpgcheck=1\nrepo_gpgcheck=1\ngpgkey=file:///o/src/andromeda-release.asc\n" "$RPM_REPO_URL" > /etc/zypp/repos.d/andromeda.repo
      zypper --non-interactive refresh andromeda
    fi
  fi
  if [ "$PKG_MGR" = dnf ]; then
    dnf install -y --nogpgcheck "${rpms[@]}" 2>&1 | tee /o/install.log || exit 12
  else
    zypper --non-interactive install --allow-unsigned-rpm "${rpms[@]}" 2>&1 | tee /o/install.log || exit 12
  fi
' || status=$?
trim_cache
[[ -z ${RPM_CHECK:-} ]] || keep_libghostty "$OUT/src" "$CCACHE"
count=$(find "$OUT/rpms" -name '*.rpm' 2> /dev/null | wc -l || echo 0)
case $status in
  0) echo "PASS: $count rpms built and installed" ;;
  11) echo "FAIL build: $(tail -n 3 "$OUT/build.log")" ;;
  12) echo "FAIL install: $(tail -n 3 "$OUT/install.log")" ;;
  *) echo "FAIL: container exit $status" ;;
esac
exit "$status"
