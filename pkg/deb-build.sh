#!/usr/bin/env bash
# Usage (from debian/rules, at the source root): pkg/deb-build.sh build|install
# Ubuntu packages. Install steps come from the PKGBUILD's package_*() functions, so both distros share one install
# list. The build differs from PKGBUILD build(): no Link (it ships its own deb), and the update crates use apt.
set -euo pipefail
root=$PWD
srcdir=$root/debian/build
mkdir -p "$srcdir"
ln -sfn "$root" "$srcdir/desktop"

# The flags of Arch's arch-meson, except the wrap mode (the wraps download). --libdir=lib as on Arch: the fixed
# /usr/lib/andromeda paths and the PKGBUILD install steps expect it, not Debian's multiarch dir.
# A kept build dir (tools/ubuntu-deb.sh builds incrementally) is reconfigured, so changed flags still apply.
arch-meson() {
  local reconfigure=()
  _build_dir "$1" "$2"
  [[ -f $2/build.ninja ]] && reconfigure=(--reconfigure)
  meson setup "${reconfigure[@]}" --prefix=/usr --libdir=lib --libexecdir=lib --sbindir=bin --buildtype=plain \
    --auto-features=enabled -Db_pie=true "$@"
}

# shellcheck source=PKGBUILD
source "$root/pkg/PKGBUILD"
cd "$srcdir"

case ${1:-} in
  build)
    # The flags dpkg-buildpackage exported, which meson takes: a cache that misses shows whether they changed.
    echo "build flags: CFLAGS=${CFLAGS:-} CXXFLAGS=${CXXFLAGS:-} LDFLAGS=${LDFLAGS:-}"
    # As ANDROMEDA_SYMBOLS=1 in the PKGBUILD, for every cargo build below, the ones meson starts too: dh_strip moves the
    # debug info into the -dbgsym packages.
    [[ -n ${DEB_CHECK:-} ]] || export CARGO_PROFILE_RELEASE_DEBUG=2 CARGO_PROFILE_RELEASE_STRIP=none
    # Ubuntu has no zig 0.17: the script fetches the pinned one.
    [[ -n ${ANDROMEDA_CORE:-} ]] || ! _needs_libghostty || desktop/tools/build-libghostty.sh
    if [[ -n ${ANDROMEDA_APP:-} ]]; then
      _setup_apps "${_app_units[@]}"
      _compile_apps "${_app_units[@]}"
      exit 0
    fi
    # ANDROMEDA_ONLY="shell" (a unit release): build only those units, as the PKGBUILD's _want.
    want() { [[ -z ${ANDROMEDA_ONLY:-} || " $ANDROMEDA_ONLY " == *" $1 "* ]]; }
    # As PKGBUILD build(): the patched wlroots and libliftoff wraps.
    want compositor && arch-meson desktop/compositor build-compositor -Dcpp_std=c++23 -Dtests=disabled -Db_lto=true \
      --force-fallback-for=wlroots-0.20,libliftoff \
      -Dwlroots:libliftoff=enabled -Dlibliftoff:default_library=shared -Dlibliftoff:werror=false
    { want shell || want greeter; } && arch-meson desktop/shell build-shell -Dcpp_std=c++23 -Dtests=disabled -Db_lto=true -Dandromeda-ui:dev_tokens=false
    want portal && arch-meson desktop/portal build-portal -Dcpp_std=c++23 -Dtests=disabled -Db_lto=true
    [[ -n ${ANDROMEDA_ONLY:-} ]] || arch-meson desktop/indexer build-indexer -Dtests=disabled -Db_lto=true
    want preview && arch-meson desktop/andromeda-preview build-preview -Dcpp_std=c++23 -Dtests=disabled -Db_lto=true -Dandromeda-ui:dev_tokens=false
    if [[ -z ${ANDROMEDA_CORE:-} ]]; then
      parts=$(python3 "$root/tools/app_definition.py" build-apps)
      read -ra apps <<< "$parts"
      _setup_apps "${apps[@]}"
    fi
    for dir in compositor shell portal preview; do want $dir && _compile build-$dir; done
    want shell || ! want greeter || _compile build-shell tools/greeter-apply-appearance/andromeda-greeter-apply-appearance
    [[ -n ${ANDROMEDA_ONLY:-} ]] || _compile build-indexer
    [[ -n ${ANDROMEDA_CORE:-} ]] || _compile_apps "${apps[@]}"
    want preview && _crates preview desktop/andromeda-preview/helper/Cargo.toml desktop/andromeda-preview/pdf/Cargo.toml desktop/andromeda-preview/thumbnailer/Cargo.toml
    [[ -n ${ANDROMEDA_ONLY:-} ]] || _crates index desktop/indexer/extract/Cargo.toml
    if want system; then
      cargo build --locked --release --manifest-path desktop/system/Cargo.toml --workspace \
        --exclude andromeda-update --exclude andromeda-update-helper --exclude andromeda-app-updater
      cargo build --locked --release --manifest-path desktop/system/Cargo.toml -p andromeda-update \
        -p andromeda-update-helper --no-default-features --features apt
      _crates system desktop/system/Cargo.toml
    fi
    if want greetd; then
      # andromeda-greetd: the PKGBUILD source pin plus our patches (a kept tree is already patched).
      if [[ ! -d greetd ]]; then
        git clone -q https://git.sr.ht/~kennylevinsen/greetd greetd
        git -C greetd checkout -q "${source[1]##*#commit=}"
        for patch in desktop/session/greetd/patches/*.patch; do patch -d greetd -Np1 < "$patch"; done
      fi
      cargo build --locked --release --manifest-path greetd/Cargo.toml -p greetd
      _crates greetd greetd/greetd/Cargo.toml
    fi
    ;;
  install)
    pairs=$(python3 "$root/tools/app_definition.py" pairs "${pkgname[@]}")
    mapfile -t debs <<< "$pairs"
    for pair in "${debs[@]}"; do
      read -r fn pkgname <<< "$pair"
      pkgdir=$root/debian/$pkgname
      mkdir -p "$pkgdir"
      # The licence texts stay in /usr/share/licenses, as on Arch; debian/copyright sums them up.
      "package_$fn"
    done
    [[ -z ${ANDROMEDA_APP:-} ]] || exit 0
    "$root/tools/deb-pam.sh" \
      "$root"/debian/*/etc/pam.d/*
    # Arch's system-auth counts wrong passwords with pam_faillock; common-auth does not, so the lock screen's stack does.
    if [[ -d $root/debian/andromeda-shell/etc/pam.d ]]; then
      install -m644 "$root"/session/pam.d/debian/andromeda-lock{,-failed} "$root/debian/andromeda-shell/etc/pam.d/"
    fi
    # The pacman hook's apt equal is the dpkg trigger in debian/andromeda-system.triggers.
    [[ ! -d $root/debian/andromeda-system/usr/share/libalpm ]] || rm -r "$root/debian/andromeda-system/usr/share/libalpm"
    ;;
  *)
    echo "usage: $0 build|install" >&2
    exit 2
    ;;
esac
