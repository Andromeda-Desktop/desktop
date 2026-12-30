#!/usr/bin/env bash
# The early channel's newest packages as one snapshot, and its way into the stable channel (promote-stable.yml).
#   tools/freeze-stable.sh freeze DIR PUBLIC_KEY    takes the newest packages of all three systems into DIR
#   tools/freeze-stable.sh restore RUN DIR          takes the snapshot of an earlier passed promotion into DIR
#   tools/freeze-stable.sh publish SYSTEM DIR       makes the stable index list exactly DIR's packages
set -euo pipefail
here=$(dirname "$(realpath "$0")")
repo=${GITHUB_REPOSITORY:?}
systems=(arch ubuntu debian)
receipt=stable-packages-v1.json
# shellcheck source=tools/repo-index.sh
source "$here/repo-index.sh"

channel() {
  case $1 in
    arch) kind=arch early=repo stable=stable ;;
    ubuntu) kind=apt early=repo stable=stable ;;
    debian) kind=apt early=debian stable=stable-debian ;;
    *) return 2 ;;
  esac
}

core_tag() {
  local refs
  refs=$(git ls-remote --tags --sort=-version:refname origin 'refs/tags/v[0-9]*') || return 1
  awk '$2 !~ /\^\{\}$/ && !ref { ref = $2; sha = $1 }
       $2 ~ /\^\{\}$/ { peeled[substr($2, 1, length($2)-3)] = $1 }
       END { if (!ref) exit 1; tag = ref; sub(/^refs\/tags\//, "", tag); print tag, (ref in peeled ? peeled[ref] : sha) }' <<< "$refs"
}

# The complete test runs on the core tag's commit, so a unit released by itself after it (<unit>-v*) was never in one.
untested_units() {
  local commit=$1 refs tag sha status
  refs=$(git ls-remote --tags --sort=-version:refname origin 'refs/tags/*-v20*') || return 1
  while read -r tag sha; do
    [[ $sha != "$commit" ]] || continue
    status=$(gh api "repos/$repo/compare/$commit...$sha?per_page=1" -q .status) || return 1
    [[ $status == behind || $status == identical ]] || echo "$tag"
  done < <(awk '{ ref = substr($2, 11) }
    sub(/\^\{\}$/, "", ref) { sha[ref] = $1; next }
    { if (!(ref in sha)) sha[ref] = $1; unit = ref; sub(/-v20.*/, "", unit); if (!(unit in newest)) newest[unit] = ref }
    END { for (unit in newest) print newest[unit], sha[newest[unit]] }' <<< "$refs")
}

read_indexes() {
  local dir=$1 system
  for system in "${systems[@]}"; do
    channel "$system"
    release=$early
    mkdir -p "$dir/$system" || return 1
    download_index "$dir/$system" && signed_index "$dir/$system" || return 1
  done
}

verify_packages() {
  local dir=$1 suffix=$2 entries file sum bytes
  entries=$(jq -er --arg suffix "$suffix" '
    .packages | select(length > 0 and (map(.file) | length == (unique | length)))[] |
    select((.file | test("^[A-Za-z0-9+@_~.-]+$") and endswith("." + $suffix)) and
           (.sha256 | test("^[a-f0-9]{64}$")) and (.size | type == "number")) |
    [.file, .sha256, .size] | @tsv' "$dir/manifest.json") || return 1
  [[ $(wc -l <<< "$entries") == "$(jq '.packages | length' "$dir/manifest.json")" ]] || return 1
  [[ $(cut -f1 <<< "$entries" | sort) == "$(find "$dir" -maxdepth 1 -name "*.$suffix" -printf '%f\n' | sort)" ]] || return 1
  while IFS=$'\t' read -r file sum bytes; do
    if [[ ! -f $dir/$file || -L $dir/$file || $(stat -c %s "$dir/$file") != "$bytes" ]] ||
      ! (cd "$dir" && sha256sum -c --status <<< "$sum  $file"); then
      echo "::error::freeze-stable: $file differs from the signed index" >&2
      return 1
    fi
  done <<< "$entries"
}

load_key() {
  gpg --batch --import "$1"
  key=$(gpg --show-keys --with-colons "$1" | awk -F: '/^fpr/ { print $10; exit }')
  [[ -n $key ]]
}

check_receipt() {
  local system=$1 dir=$2
  signed --verify "$dir/$receipt.sig" "$dir/$receipt" || {
    echo "::error::freeze-stable: missing or invalid signed package receipt" >&2
    return 1
  }
  python3 "$here/stable-package-receipt.py" check "$system" "$dir/$receipt" "$dir/manifest.json"
}

download_packages() {
  local system dir packages file suffix patterns=()
  mkdir -p "$work/frozen" || return 1
  gh release download "$tag" -R "$repo" -D "$work/frozen" -p "$receipt" -p "$receipt.sig" || {
    echo "::error::freeze-stable: no package receipt for $tag; a common release with recorded packages is required" >&2
    return 1
  }
  for system in "${systems[@]}"; do
    channel "$system"
    release=$early
    suffix=deb
    if [[ $kind == arch ]]; then suffix=pkg.tar.zst; fi
    dir=$work/frozen/$system
    mkdir -p "$dir" || return 1
    packages=$("$here/repo-check.py" "$kind" "$work/before/$system/$(index_file)" --latest-assets) || return 1
    jq --arg tag "$tag" --arg commit "$commit" '{tag: $tag, commit: $commit, packages: .}' \
      <<< "$packages" > "$dir/manifest.json" || return 1
    patterns=()
    while IFS= read -r file; do patterns+=(-p "$file"); done < <(jq -r '.[].file' <<< "$packages")
    gh release download "$release" -R "$repo" -D "$dir" "${patterns[@]}" || return 1
    verify_packages "$dir" "$suffix" || return 1
    cp "$work/frozen/$receipt" "$work/frozen/$receipt.sig" "$dir/" || return 1
    check_receipt "$system" "$dir" || return 1
  done
  rm "$work/frozen/$receipt" "$work/frozen/$receipt.sig" || return 1
  channel arch
  dir=$work/frozen/arch
  gh release download "$early" -R "$repo" -D "$dir" -p install.sh -p andromeda-release.asc &&
    cmp "$dir/andromeda-release.asc" "$public_key" &&
    (cd "$dir" && sha256sum install.sh andromeda-release.asc > support.sha256)
}

freeze() {
  local dest=$1 public_key=$2 work tag commit core status attempt untested
  mkdir "$dest"
  work=$(mktemp -d)
  trap 'rm -rf "$work"' EXIT
  load_key "$public_key"
  for attempt in 1 2 3; do
    rm -rf "$work/before" "$work/after" "$work/frozen"
    if core=$(core_tag) && read_indexes "$work/before"; then
      read -r tag commit <<< "$core"
      untested=$(untested_units "$commit")
      if [[ -n $untested ]]; then
        echo "::error::freeze-stable: released by itself after $tag, so no complete test covers it:" $untested "(start a common release first: just release)" >&2
        exit 1
      fi
      status=0
      download_packages || status=$?
      if read_indexes "$work/after" && diff -qr "$work/before" "$work/after" && [[ $(core_tag) == "$core" ]]; then
        if ((status != 0)); then exit "$status"; fi
        mv "$work/frozen/"* "$dest/"
        echo "Froze all three early indexes at $tag ($commit)"
        exit 0
      fi
    fi
    echo "::warning::freeze-stable: early indexes or core tag changed or could not be verified ($attempt/3)" >&2
  done
  echo "::error::freeze-stable: could not freeze all three early indexes" >&2
  exit 1
}

publish() {
  local system=$1 dir=$2 suffix=deb
  channel "$system"
  if [[ $kind == arch ]]; then
    suffix=pkg.tar.zst
    (cd "$dir" && sha256sum -c --strict support.sha256)
  fi
  load_key "$here/../andromeda-release.asc"
  check_receipt "$system" "$dir"
  verify_packages "$dir" "$suffix"
  exec "$here/repo-publish.sh" "$kind" "$stable" "$dir" --exact
}

restore() {
  local run=$1 dest=$2 system work public_key=$3 suffix
  if [[ ! $run =~ ^[1-9][0-9]*$ ]] ||
    ! gh api "repos/$repo/actions/runs/$run" | jq -e --arg repo "$repo" '
      .event == "workflow_dispatch" and .path == ".github/workflows/promote-stable.yml" and
      .repository.full_name == $repo and .head_repository.full_name == $repo and .head_branch == "main" and
      .status == "completed" and .conclusion == "success"' > /dev/null; then
    echo "::error::freeze-stable: from_run must be a passed promote-stable.yml run on main in this repository" >&2
    exit 1
  fi
  # Roll back to the same signed build receipt, not today's moving indexes. Old
  # promotions without a receipt are deliberately ineligible.
  load_key "$public_key"
  work=$(mktemp -d)
  trap 'rm -rf "$work"' EXIT
  for system in "${systems[@]}"; do
    gh run download "$run" -R "$repo" -n "frozen-$system" -D "$work/$system"
    check_receipt "$system" "$work/$system"
    suffix=deb
    if [[ $system == arch ]]; then suffix=pkg.tar.zst; fi
    verify_packages "$work/$system" "$suffix"
    cmp "$work/arch/$receipt" "$work/$system/$receipt"
  done
  mkdir "$dest"
  mv "$work/"* "$dest/"
  rm -rf "$work"
  trap - EXIT
}

case $1 in
  freeze) freeze "$2" "$(realpath "$3")" ;;
  restore) restore "$2" "$3" "${4:-$here/../andromeda-release.asc}" ;;
  publish) publish "$2" "$3" ;;
  *) exit 2 ;;
esac
