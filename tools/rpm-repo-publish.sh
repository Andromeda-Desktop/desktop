#!/usr/bin/env bash
# Signs RPM packages and merges them into a signed RPM repository (createrepo_c + repodata/repomd.xml.asc).
# Keeps tools/publish-lock.sh and tools/repo-publish.sh's verification rule: only merges an index signed by RELEASE_GPG_KEY.
# GitHub Releases cannot serve a repodata/ subdirectory, so publishing uses RPM_REPO_DIR or RPM_REPO_RSYNC.
#   tools/rpm-repo-publish.sh RELEASE DIR    DIR holds *.rpm
# Env: GH_TOKEN, GITHUB_REPOSITORY, RELEASE_GPG_KEY, [RELEASE_GPG_PASSPHRASE],
#      [RPM_REPO_DIR | RPM_REPO_RSYNC], [RPM_REPO_URL], [PUBLISH=true|false].
set -euo pipefail
release=$1 src=$(realpath "$2")
repo=${GITHUB_REPOSITORY:?}
out=$PWD/repo-out
here=$(dirname "$(realpath "$0")")
checker=$here/../packaging/rpm/repo-check.py
rpm_versions=3

echo "$RELEASE_GPG_KEY" | gpg --batch --import 2> /dev/null
key=$(gpg --list-secret-keys --with-colons | awk -F: '/^fpr/{print $10; exit}')
pass_file=$(mktemp)
chmod 600 "$pass_file"
[[ -z ${RELEASE_GPG_PASSPHRASE:-} ]] || printf '%s' "$RELEASE_GPG_PASSPHRASE" > "$pass_file"
sign_args=(--batch --pinentry-mode loopback --passphrase-file "$pass_file")
lock_held=0
cleanup() {
  rm -f "$pass_file"
  [[ $lock_held -eq 0 ]] || publish_unlock
}
trap cleanup EXIT

signed() {
  local status good
  status=$(gpg --batch --status-fd 3 "$@" 3>&1 > /dev/null 2>&1) || return 1
  good=$(awk '$2 == "VALIDSIG" { print $NF }' <<< "$status")
  [[ $good == "$key" ]]
}

published_ok() {
  local dir=$1
  [[ -f $dir/repodata/repomd.xml && -f $dir/repodata/repomd.xml.asc ]] || return 1
  signed --verify "$dir/repodata/repomd.xml.asc" "$dir/repodata/repomd.xml"
}

fetch_base() {
  local dir=$1
  rm -rf "$dir" && mkdir -p "$dir"
  if [[ -n ${RPM_REPO_DIR:-} && -d $RPM_REPO_DIR/repodata ]]; then
    cp -a "$RPM_REPO_DIR/." "$dir/"
  elif [[ -n ${RPM_REPO_RSYNC:-} ]]; then
    rsync -a --delete "$RPM_REPO_RSYNC/" "$dir/" || true
  fi
  if [[ ! -d $dir/repodata ]]; then
    mkdir -p "$dir"
    return 0
  fi
  if published_ok "$dir"; then
    return 0
  fi
  if [[ -f $dir/index-rpm.gpg ]] && signed --output "$dir/index.tar" --decrypt "$dir/index-rpm.gpg"; then
    rm -rf "$dir/repodata"
    tar -xf "$dir/index.tar" -C "$dir" --no-same-owner repodata
    rm -f "$dir/index.tar"
    echo "::warning::rpm-repo-publish: published repomd.xml did not match its signature; using last whole index" >&2
    return 0
  fi
  echo "::error::rpm-repo-publish: published repodata of $release is not signed by the release key; nothing is merged" >&2
  exit 1
}

sign_rpms() {
  local extra
  extra="${sign_args[*]}"
  rpmsign --define "_gpg_name $key" --define "_gpg_sign_cmd_extra_args $extra" --addsign "$@"
}

unmet() {
  [[ ! -f $1/repodata/repomd.xml ]] || python3 "$checker" "$1" 2> /dev/null || true
}

if [[ ${PUBLISH:-true} == true ]]; then
  if [[ -z ${RPM_REPO_DIR:-} && -z ${RPM_REPO_RSYNC:-} ]]; then
    echo "::error::rpm-repo-publish: set RPM_REPO_DIR or RPM_REPO_RSYNC (GitHub Releases cannot serve repodata/)" >&2
    exit 1
  fi
  # shellcheck source=tools/publish-lock.sh
  source "$here/publish-lock.sh"
  publish_lock "repo-rpm-$release"
  lock_held=1
fi

rm -rf "$out" "$out.base"
mkdir -p "$out"
fetch_base "$out.base"
if [[ -d $out.base/repodata ]]; then
  cp -a "$out.base/." "$out/"
  rm -f "$out/index-rpm.gpg"
fi

shopt -s nullglob
new_rpms=("$src"/*.rpm)
if ((!${#new_rpms[@]})); then
  echo "::error::rpm-repo-publish: no .rpm files in $src" >&2
  exit 1
fi
copied=()
for pkg in "${new_rpms[@]}"; do
  base=$(basename "$pkg")
  cp "$pkg" "$out/$base"
  copied+=("$out/$base")
done
sign_rpms "${copied[@]}"
createrepo_c --update "$out"

# Retain newest $rpm_versions per (name, arch) and regenerate metadata when anything is pruned.
mapfile -t gone < <(python3 "$checker" "$out" --older "$rpm_versions" | awk '{print $2}')
if ((${#gone[@]})); then
  for rel in "${gone[@]}"; do rm -f "$out/$rel"; done
  createrepo_c --update "$out"
fi
gpg --batch --yes "${sign_args[@]}" --armor --detach-sign -u "$key" -o "$out/repodata/repomd.xml.asc" "$out/repodata/repomd.xml"

added=$(comm -13 <(unmet "$out.base" | sort) <(unmet "$out" | sort))
if [[ -n $added ]]; then
  echo "::error::rpm-repo-publish: the merged index gets unmet dependencies:" >&2
  echo "$added" >&2
  exit 1
fi
kept=$(unmet "$out")
[[ -z $kept ]] || echo "::warning::rpm-repo-publish: the index still has unmet dependencies: $kept" >&2

tar -cf - -C "$out" repodata | gpg --batch --yes "${sign_args[@]}" --sign -u "$key" -o "$out/index-rpm.gpg"

if [[ ${PUBLISH:-true} != true ]]; then
  echo "rpm-repo-publish: dry run, signed repository in $out"
  exit 0
fi

if [[ -n ${RPM_REPO_DIR:-} ]]; then
  mkdir -p "$RPM_REPO_DIR"
  rsync -a --delete "$out/" "$RPM_REPO_DIR/"
  check_dir=$RPM_REPO_DIR
else
  rsync -a --delete "$out/" "$RPM_REPO_RSYNC/"
  check_dir=$(mktemp -d)
  trap 'rm -rf "$check_dir"; cleanup' EXIT
  rsync -a "$RPM_REPO_RSYNC/repodata/" "$check_dir/repodata/"
fi
published_ok "$check_dir" || { echo "::error::rpm-repo-publish: readback signature check failed" >&2; exit 1; }
echo "rpm-repo-publish: signed RPM repository for $release published"
