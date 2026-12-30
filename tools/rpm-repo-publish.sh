#!/usr/bin/env bash
# Signs RPM packages and publishes them to GitHub Releases under:
#   rpm/<system>/repodata   (metadata assets served at .../releases/download/rpm/<system>/repodata/<file>)
#   rpm/<system>/packages   (RPM assets served at .../releases/download/rpm/<system>/packages/<file>)
# Keeps tools/publish-lock.sh and tools/repo-publish.sh's verification rules: merges only metadata signed by
# RELEASE_GPG_KEY, refuses downgrades and newly unmet dependencies, uploads checksum-named metadata first,
# index-rpm.gpg before repomd.xml.asc and repomd.xml last, and deletes old assets only after readback and >1h age.
#   tools/rpm-repo-publish.sh SYSTEM DIR    DIR holds *.rpm
# Env: GH_TOKEN, GITHUB_REPOSITORY, RELEASE_GPG_KEY, [RELEASE_GPG_PASSPHRASE], [PUBLISH=true|false].
set -euo pipefail
if (($# != 2)); then
  echo "usage: $0 SYSTEM DIR" >&2
  exit 2
fi
system=$1
src=$(realpath "$2")
if [[ ! $system =~ ^[a-z0-9][a-z0-9._-]*$ ]]; then
  echo "::error::rpm-repo-publish: invalid system name '$system'" >&2
  exit 2
fi
repo=${GITHUB_REPOSITORY:?}
publish=${PUBLISH:-true}
meta_tag="rpm/$system/repodata"
pkg_tag="rpm/$system/packages"
out=$PWD/repo-out
here=$(dirname "$(realpath "$0")")
checker=$here/../packaging/rpm/repo-check.py
rpm_versions=3
retain_seconds=3600

work=$(mktemp -d)
echo "$RELEASE_GPG_KEY" | gpg --batch --import 2> /dev/null
key=$(gpg --list-secret-keys --with-colons | awk -F: '/^fpr/{print $10; exit}')
if [[ -z $key ]]; then
  echo "::error::rpm-repo-publish: RELEASE_GPG_KEY contains no secret key" >&2
  exit 1
fi
pass_file=$work/pass
(umask 077 && : > "$pass_file")
[[ -z ${RELEASE_GPG_PASSPHRASE:-} ]] || printf '%s' "$RELEASE_GPG_PASSPHRASE" > "$pass_file"
sign_args=(--batch --pinentry-mode loopback --passphrase-file "$pass_file")
lock_held=0
cleanup() {
  rm -rf "$work"
  [[ $lock_held -eq 0 ]] || publish_unlock
}
trap cleanup EXIT

api_tag() { printf '%s' "${1//\//%2F}"; }

check_asset_name() {
  local name=$1 bad
  if [[ ! $name =~ ^[A-Za-z0-9][A-Za-z0-9._-]*$ || $name == *..* || $name == *. ]]; then
    bad=${name//[A-Za-z0-9._-]/}
    echo "::error::rpm-repo-publish: asset name '$name' would be changed or rejected by GitHub Releases${bad:+ (disallowed: $bad)}" >&2
    exit 1
  fi
}

release_id() {
  gh api "repos/$repo/releases/tags/$(api_tag "$1")" -q .id 2> /dev/null || true
}

ensure_release() {
  local tag=$1 id
  id=$(release_id "$tag")
  if [[ -n $id ]]; then
    printf '%s\n' "$id"
    return 0
  fi
  gh release create "$tag" -R "$repo" --latest=false --title "$tag" --notes "RPM repository assets for $tag" > /dev/null
  id=$(release_id "$tag")
  [[ -n $id ]] || { echo "::error::rpm-repo-publish: failed to resolve release id for $tag" >&2; exit 1; }
  printf '%s\n' "$id"
}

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

download_referenced_metadata() {
  local dir=$1 files=() f
  mapfile -t files < <(python3 "$checker" "$dir" --metadata-files) || return 1
  ((${#files[@]} > 0)) || return 1
  for f in "${files[@]}"; do
    gh release download "$meta_tag" -R "$repo" -D "$dir/repodata" -p "$f" 2> /dev/null || return 1
  done
  python3 "$checker" "$dir" --verify-repomd > /dev/null 2>&1
}

fetch_base() {
  local dir=$1 id assets try
  rm -rf "$dir" && mkdir -p "$dir/repodata"
  id=$(release_id "$meta_tag")
  if [[ -z $id ]]; then
    return 0
  fi
  assets=$(gh api --paginate "repos/$repo/releases/$id/assets?per_page=100" -q '.[].name')
  if ! grep -Eqx 'repomd\.xml|repomd\.xml\.asc|index-rpm\.gpg' <<< "$assets"; then
    return 0
  fi
  for try in 1 2 3 4; do
    rm -rf "$dir" && mkdir -p "$dir/repodata"
    gh release download "$meta_tag" -R "$repo" -D "$dir/repodata" -p repomd.xml -p repomd.xml.asc 2> /dev/null || true
    if published_ok "$dir" && download_referenced_metadata "$dir"; then
      return 0
    fi
    ((try == 4)) || sleep 20
  done
  rm -rf "$dir" && mkdir -p "$dir"
  if gh release download "$meta_tag" -R "$repo" -D "$dir" -p index-rpm.gpg 2> /dev/null \
    && signed --output "$dir/index.tar" --decrypt "$dir/index-rpm.gpg" \
    && tar -xf "$dir/index.tar" -C "$dir" --no-same-owner repodata \
    && rm -f "$dir/index.tar" \
    && python3 "$checker" "$dir" --verify-repomd > /dev/null 2>&1; then
    echo "::warning::rpm-repo-publish: published repodata of $meta_tag did not fit its signature; merging into the last whole index" >&2
    return 0
  fi
  echo "::error::rpm-repo-publish: published repodata of $meta_tag is not signed by the release key; nothing is merged" >&2
  exit 1
}

sign_rpms() {
  local extra="${sign_args[*]}"
  rpmsign --define "_gpg_name $key" --define "_gpg_sign_cmd_extra_args $extra" --addsign "$@"
}

unmet() {
  local dir=$1 out_file=$2 rc=0
  if [[ ! -f $dir/repodata/repomd.xml ]]; then
    : > "$out_file"
    return 0
  fi
  python3 "$checker" "$dir" > "$out_file" 2> "$work/check.err" || rc=$?
  if ((rc != 0 && rc != 1)); then
    cat "$work/check.err" >&2
    exit 1
  fi
}

iso_to_epoch() {
  python3 -c 'import datetime, sys; print(int(datetime.datetime.fromisoformat(sys.argv[1].replace("Z", "+00:00")).timestamp()))' "$1"
}

prune_old_assets() {
  local check_dir=$1 meta_id=$2 pkg_id=$3
  local cutoff keep_meta keep_pkgs asset_id name ts age_epoch pkg_count
  keep_meta=$(python3 "$checker" "$check_dir" --metadata-files)
  keep_pkgs=$(python3 "$checker" "$check_dir" --package-files | sed 's|^packages/||')
  pkg_count=$(grep -c '[^[:space:]]' <<< "$keep_pkgs" || true)
  if ((pkg_count == 0)); then
    echo "::error::rpm-repo-publish: the merged index lists no package; nothing is pruned" >&2
    exit 1
  fi
  cutoff=$(($(date +%s) - retain_seconds))

  gh api --paginate "repos/$repo/releases/$meta_id/assets?per_page=100" -q '.[] | "\(.id) \(.name) \(.updated_at // .created_at)"' |
    while read -r asset_id name ts; do
      [[ -n $asset_id && -n $name && -n $ts ]] || continue
      case $name in
        repomd.xml | repomd.xml.asc | index-rpm.gpg) continue ;;
      esac
      grep -qxF "$name" <<< "$keep_meta" && continue
      age_epoch=$(iso_to_epoch "$ts")
      if ((age_epoch < cutoff)); then
        echo "rpm-repo-publish: pruning old metadata $name"
        gh api -X DELETE "repos/$repo/releases/assets/$asset_id" > /dev/null
      fi
    done

  gh api --paginate "repos/$repo/releases/$pkg_id/assets?per_page=100" -q '.[] | "\(.id) \(.name) \(.updated_at // .created_at)"' |
    while read -r asset_id name ts; do
      [[ -n $asset_id && -n $name && -n $ts && $name == *.rpm ]] || continue
      grep -qxF "$name" <<< "$keep_pkgs" && continue
      age_epoch=$(iso_to_epoch "$ts")
      if ((age_epoch < cutoff)); then
        echo "rpm-repo-publish: pruning old package $name"
        gh api -X DELETE "repos/$repo/releases/assets/$asset_id" > /dev/null
      fi
    done
}

shopt -s nullglob
new_rpms=("$src"/*.rpm)
if ((!${#new_rpms[@]})); then
  echo "::error::rpm-repo-publish: no .rpm files in $src" >&2
  exit 1
fi
expected_names=()
for pkg in "${new_rpms[@]}"; do
  base=$(basename "$pkg")
  check_asset_name "$base"
  expected_names+=("$base")
done

if [[ $publish == true ]]; then
  # shellcheck source=tools/publish-lock.sh
  source "$here/publish-lock.sh"
  publish_lock "repo-rpm-$system"
  lock_held=1
fi

base_dir=$work/base
new_dir=$work/new
merged_dir=$work/merged
mkdir -p "$new_dir/packages" "$merged_dir"
fetch_base "$base_dir"

copied=()
for pkg in "${new_rpms[@]}"; do
  base=$(basename "$pkg")
  cp "$pkg" "$new_dir/packages/$base"
  copied+=("$new_dir/packages/$base")
done
sign_rpms "${copied[@]}"
createrepo_c --unique-md-filenames --no-database "$new_dir"

python3 "$checker" "$new_dir" --check-downgrade "$base_dir"

if [[ -f $base_dir/repodata/repomd.xml ]]; then
  mergerepo_c --all --omit-baseurl --no-database --outputdir "$merged_dir" --repo "$new_dir" --repo "$base_dir"
else
  cp -a "$new_dir/repodata" "$merged_dir/repodata"
fi
python3 "$checker" "$merged_dir" --prune "$rpm_versions"
python3 "$checker" "$merged_dir" --verify-repomd
python3 "$checker" "$merged_dir" --package-files > "$work/pkg-hrefs"

unmet "$base_dir" "$work/unmet.base"
unmet "$merged_dir" "$work/unmet.merged"
added=$(comm -13 <(sort "$work/unmet.base") <(sort "$work/unmet.merged"))
if [[ -n $added ]]; then
  echo "::error::rpm-repo-publish: the merged index gets unmet dependencies:" >&2
  echo "$added" >&2
  exit 1
fi
kept=$(cat "$work/unmet.merged")
[[ -z $kept ]] || echo "::warning::rpm-repo-publish: the index still has unmet dependencies: $kept" >&2

gpg --batch --yes "${sign_args[@]}" --armor --detach-sign -u "$key" -o "$merged_dir/repodata/repomd.xml.asc" "$merged_dir/repodata/repomd.xml"
mapfile -t meta_names < <(python3 "$checker" "$merged_dir" --metadata-files)
meta_paths=()
for name in "${meta_names[@]}"; do
  check_asset_name "$name"
  meta_paths+=("$merged_dir/repodata/$name")
done
whole_bundle=$work/index-rpm.gpg
tar -cf - -C "$merged_dir" repodata | gpg --batch --yes "${sign_args[@]}" --sign -u "$key" -o "$whole_bundle"

if [[ $publish != true ]]; then
  rm -rf "$out"
  mkdir -p "$out"
  cp -a "$merged_dir/repodata" "$out/repodata"
  cp -a "$new_dir/packages" "$out/packages"
  echo "rpm-repo-publish: dry run, signed repository in $out"
  exit 0
fi

meta_id=$(ensure_release "$meta_tag")
pkg_id=$(ensure_release "$pkg_tag")

# Upload packages and checksum-named metadata first; index-rpm.gpg precedes repomd.xml.asc and repomd.xml so a
# crash between the signature and repomd.xml stays recoverable even on the first publish.
gh release upload "$pkg_tag" -R "$repo" --clobber "${copied[@]}"
gh release upload "$meta_tag" -R "$repo" --clobber "${meta_paths[@]}"
gh release upload "$meta_tag" -R "$repo" --clobber "$whole_bundle"
gh release upload "$meta_tag" -R "$repo" --clobber "$merged_dir/repodata/repomd.xml.asc"
gh release upload "$meta_tag" -R "$repo" --clobber "$merged_dir/repodata/repomd.xml"

check_dir=$work/readback
mkdir -p "$check_dir/repodata"
gh release download "$meta_tag" -R "$repo" -D "$check_dir/repodata" -p repomd.xml -p repomd.xml.asc
published_ok "$check_dir" || { echo "::error::rpm-repo-publish: readback signature check failed" >&2; exit 1; }
download_referenced_metadata "$check_dir" || { echo "::error::rpm-repo-publish: readback metadata verification failed" >&2; exit 1; }
python3 "$checker" "$check_dir" --package-files | sed 's|^packages/||' | sort -u > "$work/readback.pkgs"
missing=$(comm -23 <(printf '%s\n' "${expected_names[@]}" | sort -u) "$work/readback.pkgs")
if [[ -n $missing ]]; then
  echo "::error::rpm-repo-publish: readback metadata misses uploaded packages: $missing" >&2
  exit 1
fi
gh api --paginate "repos/$repo/releases/$pkg_id/assets?per_page=100" -q '.[].name' | sort -u > "$work/remote.pkgs"
missing_assets=$(comm -23 <(printf '%s\n' "${expected_names[@]}" | sort -u) "$work/remote.pkgs")
if [[ -n $missing_assets ]]; then
  echo "::error::rpm-repo-publish: release $pkg_tag misses exact asset names: $missing_assets" >&2
  exit 1
fi

prune_old_assets "$check_dir" "$meta_id" "$pkg_id"
echo "rpm-repo-publish: signed RPM repository for $system published"