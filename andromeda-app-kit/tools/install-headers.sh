#!/usr/bin/env bash
# Installs libdesk's public headers into one tree: INCDIR SRC... --protocols DIR... --generated BUILD_INCLUDE_ROOT H...
set -euo pipefail
inc="${MESON_INSTALL_DESTDIR_PREFIX}/$1"; shift
mode=src
while (($#)); do
  a=$1; shift
  case $a in
    --protocols) mode=protocols; continue ;;
    --generated) mode=generated; gen_root=$1; shift; continue ;;
  esac
  case $mode in
    src) (cd "$a" && find -L . -name '*.h' -print0 | xargs -0 -I{} install -Dm644 {} "$inc/{}") ;;
    protocols) find -L "$a" -maxdepth 1 -name '*.h' -exec install -Dm644 -t "$inc/protocols" {} + ;;
    generated)
      [[ $a == *.h ]] || continue
      # Meson passes custom target outputs relative to its top-level build directory.
      [[ $a == /* ]] || a="$MESON_BUILD_ROOT/$a"
      case $a in
        "$gen_root"/*) install -Dm644 "$a" "$inc/${a#"$gen_root"/}" ;;
        *) echo "generated header outside UI include root: $a" >&2; exit 1 ;;
      esac ;;
  esac
done
