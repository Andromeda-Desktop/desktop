#!/usr/bin/env bash
# Shared build and staging logic for Debian/Ubuntu (pkg/deb-build.sh) and RPM (packaging/rpm/andromeda.spec).
# Usage: pkg/pkg-build.sh deb|rpm build|install
set -euo pipefail
format=${1:-}
action=${2:-}
case $format in
  deb | rpm) ;;
  *) echo "usage: $0 deb|rpm build|install" >&2; exit 2 ;;
esac

root=$PWD
if [[ $format == deb ]]; then
  srcdir=$root/debian/build
  stagedir=$root/debian
  check=${DEB_CHECK:-}
else
  srcdir=${PKG_BUILD_DIR:-$root/rpmbuild/build}
  stagedir=${PKG_STAGE_DIR:-$root/rpmbuild/stage}
  check=${RPM_CHECK:-}
fi
mkdir -p "$srcdir"
ln -sfn "$root" "$srcdir/desktop"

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

apps=(files viewer player calculator editor time store notes markup wallpaper terminal)
[[ -z ${ANDROMEDA_CORE:-} ]] || apps=()

rpm_update_backend() {
  case ${PKG_PAM_VARIANT:-} in
    fedora) echo dnf ;;
    suse) echo zypper ;;
    *) echo "rpm-build: set PKG_PAM_VARIANT=fedora|suse" >&2; exit 2 ;;
  esac
}

case $action in
  build)
    echo "build flags: CFLAGS=${CFLAGS:-} CXXFLAGS=${CXXFLAGS:-} LDFLAGS=${LDFLAGS:-}"
    [[ -n $check ]] || export CARGO_PROFILE_RELEASE_DEBUG=2 CARGO_PROFILE_RELEASE_STRIP=none
    [[ -n ${ANDROMEDA_CORE:-} ]] || ! _needs_libghostty || desktop/tools/build-libghostty.sh
    if [[ -n ${ANDROMEDA_APP:-} ]]; then
      _setup_apps "${_app_units[@]}"
      _compile_apps "${_app_units[@]}"
      exit 0
    fi
    want() { [[ -z ${ANDROMEDA_ONLY:-} || " $ANDROMEDA_ONLY " == *" $1 "* ]]; }
    if [[ $format == rpm ]] && want system; then
      backend=$(rpm_update_backend)
      if ! grep -Eq "^${backend}[[:space:]]*=" desktop/system/crates/andromeda-update/Cargo.toml; then
        echo "rpm-build: system/crates/andromeda-update has no '$backend' feature yet (see system/crates/andromeda-update/src/lib.rs:3-4); refusing to fall back to arch or apt" >&2
        exit 1
      fi
    fi
    want compositor && arch-meson desktop/compositor build-compositor -Dcpp_std=c++23 -Dtests=disabled -Db_lto=true \
      --force-fallback-for=wlroots-0.20,libliftoff \
      -Dwlroots:libliftoff=enabled -Dlibliftoff:default_library=shared -Dlibliftoff:werror=false
    { want shell || want greeter; } && arch-meson desktop/shell build-shell -Dcpp_std=c++23 -Dtests=disabled -Db_lto=true -Dandromeda-ui:dev_tokens=false
    want portal && arch-meson desktop/portal build-portal -Dcpp_std=c++23 -Dtests=disabled -Db_lto=true
    [[ -n ${ANDROMEDA_ONLY:-} ]] || arch-meson desktop/indexer build-indexer -Dtests=disabled -Db_lto=true
    want preview && arch-meson desktop/andromeda-preview build-preview -Dcpp_std=c++23 -Dtests=disabled -Db_lto=true -Dandromeda-ui:dev_tokens=false
    [[ -n ${ANDROMEDA_CORE:-} ]] || _setup_apps "${apps[@]}"
    for dir in compositor shell portal preview; do want $dir && _compile build-$dir; done
    want shell || ! want greeter || _compile build-shell tools/greeter-apply-appearance/andromeda-greeter-apply-appearance
    [[ -n ${ANDROMEDA_ONLY:-} ]] || _compile build-indexer
    [[ -n ${ANDROMEDA_CORE:-} ]] || _compile_apps "${apps[@]}"
    want preview && _crates preview desktop/andromeda-preview/helper/Cargo.toml desktop/andromeda-preview/pdf/Cargo.toml desktop/andromeda-preview/thumbnailer/Cargo.toml
    [[ -n ${ANDROMEDA_ONLY:-} ]] || _crates index desktop/indexer/extract/Cargo.toml
    if want system; then
      cargo build --locked --release --manifest-path desktop/system/Cargo.toml --workspace \
        --exclude andromeda-update --exclude andromeda-update-helper --exclude andromeda-app-updater
      if [[ $format == deb ]]; then
        backend=apt
      else
        backend=$(rpm_update_backend)
      fi
      cargo build --locked --release --manifest-path desktop/system/Cargo.toml -p andromeda-update \
        -p andromeda-update-helper --no-default-features --features "$backend"
      _crates system desktop/system/Cargo.toml
    fi
    if want greetd; then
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
    declare -A pkgs=(
      [andromeda]=andromeda
      [andromeda-compositor-git]=andromeda-compositor
      [andromeda-shell-git]=andromeda-shell
      [xdg-desktop-portal-andromeda-git]=xdg-desktop-portal-andromeda
      [andromeda-system-git]=andromeda-system
      [andromeda-power-git]=andromeda-power
      [andromeda-greeter-git]=andromeda-greeter
      [andromeda-greetd]=andromeda-greetd
      [andromeda-preview-git]=andromeda-preview
      [andromeda-files-git]=andromeda-files
      [andromeda-player-git]=andromeda-player
      [andromeda-viewer-git]=andromeda-viewer
      [andromeda-calculator-git]=andromeda-calculator
      [andromeda-editor-git]=andromeda-editor
      [andromeda-time-git]=andromeda-time
      [andromeda-store-git]=andromeda-store
      [andromeda-notes-git]=andromeda-notes
      [andromeda-markup-git]=andromeda-markup
      [andromeda-wallpaper-git]=andromeda-wallpaper
      [andromeda-terminal-git]=andromeda-terminal
      [andromeda-kit-git]=andromeda-kit
      [andromeda-libdesk-git]=andromeda-libdesk
    )
    if [[ -n ${ANDROMEDA_APP:-} ]]; then
      declare -A pkgs=()
      for fn in "${pkgname[@]}"; do pkgs[$fn]=${fn%-git}; done
    fi
    [[ -z ${ANDROMEDA_CORE:-} ]] || unset 'pkgs[andromeda-files-git]' 'pkgs[andromeda-player-git]' 'pkgs[andromeda-viewer-git]' 'pkgs[andromeda-calculator-git]' 'pkgs[andromeda-editor-git]' 'pkgs[andromeda-time-git]' 'pkgs[andromeda-store-git]' 'pkgs[andromeda-notes-git]' 'pkgs[andromeda-markup-git]' 'pkgs[andromeda-wallpaper-git]' 'pkgs[andromeda-terminal-git]' 'pkgs[andromeda-kit-git]' 'pkgs[andromeda-libdesk-git]'
    if [[ -n ${ANDROMEDA_ONLY:-} ]]; then
      declare -A wanted=()
      for fn in "${pkgname[@]}"; do wanted[$fn]=${pkgs[$fn]}; done
      unset pkgs
      declare -A pkgs
      for fn in "${!wanted[@]}"; do pkgs[$fn]=${wanted[$fn]}; done
    fi
    mkdir -p "$stagedir"
    for fn in "${!pkgs[@]}"; do
      pkgname=${pkgs[$fn]}
      pkgdir=$stagedir/$pkgname
      mkdir -p "$pkgdir"
      "package_$fn"
    done
    [[ -z ${ANDROMEDA_APP:-} ]] || exit 0
    if [[ $format == deb ]]; then
      "$root/tools/deb-pam.sh" "$stagedir"/*/etc/pam.d/*
      # Arch's system-auth counts wrong passwords with pam_faillock; common-auth does not.
      if [[ -d $stagedir/andromeda-shell/etc/pam.d ]]; then
        install -m644 "$root"/session/pam.d/debian/andromeda-lock{,-failed} "$stagedir/andromeda-shell/etc/pam.d/"
      fi
    else
      variant=${PKG_PAM_VARIANT:?set PKG_PAM_VARIANT=fedora|suse}
      if [[ -d $stagedir/andromeda-shell/etc/pam.d ]]; then
        install -m644 "$root/session/pam.d/$variant/andromeda-greeter" "$stagedir/andromeda-shell/etc/pam.d/andromeda-greeter"
        install -m644 "$root/session/pam.d/$variant/andromeda-lock" "$stagedir/andromeda-shell/etc/pam.d/andromeda-lock"
        [[ ! -f $root/session/pam.d/$variant/andromeda-lock-failed ]] || \
          install -m644 "$root/session/pam.d/$variant/andromeda-lock-failed" "$stagedir/andromeda-shell/etc/pam.d/andromeda-lock-failed"
      fi
      if [[ -d $stagedir/andromeda-greeter/etc/pam.d ]]; then
        install -m644 "$root/session/pam.d/$variant/gdm-face" "$stagedir/andromeda-greeter/etc/pam.d/gdm-face"
      fi
      if [[ -d $stagedir/andromeda-greetd/etc/pam.d ]]; then
        install -m644 "$root/session/pam.d/$variant/greetd" "$stagedir/andromeda-greetd/etc/pam.d/greetd"
      fi
      # RPM enables units through systemd presets and scriptlets rather than static .wants links.
      find "$stagedir" -type l -path '*/usr/lib/systemd/*/*.wants/*' -delete
      find "$stagedir" -type d -empty -path '*/usr/lib/systemd/*/*.wants' -delete
    fi
    # Neither Debian nor RPM uses pacman hooks.
    [[ ! -d $stagedir/andromeda-system/usr/share/libalpm ]] || rm -r "$stagedir/andromeda-system/usr/share/libalpm"
    ;;
  *)
    echo "usage: $0 deb|rpm build|install" >&2
    exit 2
    ;;
esac
