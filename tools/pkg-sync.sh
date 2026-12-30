# Sourced by tools/ubuntu-deb.sh and tools/rpm-build.sh to mirror the working tree into a container build dir.

# sync_tree ROOT OUT [EXTRA_PKG_FILES...]: keeps timestamps of unchanged files and deletes files removed from ROOT.
sync_tree() {
  local root=$1 out=$2
  shift 2
  mkdir -p "$out/src/pkg"
  git -C "$root" ls-files -co --exclude-standard -z | grep -zv -e '^link/' -e '^pkg/' | sort -z > "$out/files.new"
  [[ ! -f $out/files ]] || comm -z -23 "$out/files" "$out/files.new" | (cd "$out/src" && xargs -0r rm -f --)
  rsync -a --from0 --files-from="$out/files.new" "$root/" "$out/src/"
  mv "$out/files.new" "$out/files"
  if (($#)); then
    rsync -a "$@" "$out/src/pkg/"
  fi
}

# stamp_source ROOT OUT [VERSION]: records VERSION (for releases) and the git describe string without .git.
stamp_source() {
  local root=$1 out=$2 version=${3:-}
  if [[ -n $version ]]; then
    printf '%s\n' "$version" > "$out/src/compositor/VERSION"
  fi
  git -C "$root" describe --tags --always --dirty=-dirty --abbrev=12 > "$out/src/compositor/REVISION"
}
