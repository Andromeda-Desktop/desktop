#!/usr/bin/env bash
# Moves staged package trees into BUILDROOT, installs RPM systemd presets, and emits per-package %files lists.
# Usage: packaging/rpm/stage-files.sh STAGE_DIR BUILDROOT PRESETS_DIR OUT_DIR
set -euo pipefail
stage_dir=$1 buildroot=$2 presets_dir=$3 out_dir=$4
mkdir -p "$buildroot" "$out_dir"
declare -A owners=()

quote_rpm() {
  local s=$1
  s=${s//\\/\\\\}
  s=${s//\"/\\\"}
  s=${s//%/%%}
  printf '"%s"' "$s"
}

is_owned_dir() {
  local rel=$1 pkg=$2
  case $rel in
    /usr/lib/andromeda | /usr/lib/andromeda/* | \
    /usr/lib/noctalia | /usr/lib/noctalia/* | \
    /usr/share/andromeda | /usr/share/andromeda/* | \
    /usr/share/andromeda-greeter | /usr/share/andromeda-greeter/* | \
    /usr/share/noctalia-greeter | /usr/share/noctalia-greeter/* | \
    "/usr/share/licenses/$pkg" | "/usr/share/licenses/$pkg"/*)
      return 0
      ;;
  esac
  return 1
}

for pkg_path in "$stage_dir"/*; do
  [[ -d $pkg_path ]] || continue
  pkg=$(basename "$pkg_path")
  list=$out_dir/files-$pkg
  : > "$list"

  if [[ -f $presets_dir/90-$pkg.preset ]]; then
    install -Dm644 "$presets_dir/90-$pkg.preset" "$pkg_path/usr/lib/systemd/system-preset/90-$pkg.preset"
  fi
  if [[ -f $presets_dir/90-$pkg-user.preset ]]; then
    install -Dm644 "$presets_dir/90-$pkg-user.preset" "$pkg_path/usr/lib/systemd/user-preset/90-$pkg-user.preset"
  fi

  while IFS= read -r -d '' entry; do
    rel=${entry#"$pkg_path"}
    [[ -n $rel ]] || continue
    target=$buildroot$rel
    if [[ -d $entry && ! -L $entry ]]; then
      mkdir -p "$target"
      if is_owned_dir "$rel" "$pkg"; then
        printf '%%dir %s\n' "$(quote_rpm "$rel")" >> "$list"
      fi
      continue
    fi
    if [[ -n ${owners[$rel]:-} && ${owners[$rel]} != "$pkg" ]]; then
      echo "stage-files: file $rel claimed by both ${owners[$rel]} and $pkg" >&2
      exit 1
    fi
    owners[$rel]=$pkg
    mkdir -p "$(dirname "$target")"
    cp -a --no-dereference "$entry" "$target"
    q=$(quote_rpm "$rel")
    case $rel in
      /etc/*)
        printf '%%config(noreplace) %s\n' "$q" >> "$list"
        ;;
      /usr/share/licenses/*/*)
        printf '%%license %s\n' "$q" >> "$list"
        ;;
      /usr/bin/andromeda)
        # i915 and xe grant a high-priority GPU context only with CAP_SYS_NICE.
        printf '%%caps(cap_sys_nice=ep) %s\n' "$q" >> "$list"
        ;;
      /usr/bin/andromeda-askpass)
        # %post sets group andromeda-askpass and mode 2755 after systemd-sysusers creates the group.
        printf '%%verify(not group mode) %s\n' "$q" >> "$list"
        ;;
      *)
        printf '%s\n' "$q" >> "$list"
        ;;
    esac
  done < <(find "$pkg_path" -mindepth 1 -print0 | sort -z)
done
