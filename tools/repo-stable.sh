stable_error() {
  echo "::error::$system: $*" >&2
  exit 1
}

stable_system() {
  case $kind:$1 in
    arch:repo) echo arch ;;
    apt:repo) echo ubuntu ;;
    apt:debian) echo debian ;;
    *) echo "::error::unknown Early repository $kind/$1" >&2; return 1 ;;
  esac
}

# The whole uploads of a release; none when the release does not exist.
stable_assets() {
  local id
  if ! id=$(gh api "repos/$repo/releases/tags/$1" -q .id 2>&1); then
    [[ $id == *'(HTTP 404)'* ]] || stable_error "$id"
    return 0
  fi
  gh api --paginate "repos/$repo/releases/$id/assets?per_page=100" -q '.[] | select(.state != "starter") | .name'
}

stable_generations() {
  local names generations
  names=$(stable_assets "$release") || return 1
  generations=$(awk -F- -v kind="$kind" '$1 == "index" && $2 == kind && $3 ~ /^[1-9][0-9]*$/ &&
    length($4) == 44 && $4 ~ /^[a-f0-9]+\.gpg$/ { print }' <<< "$names" | sort -V)
  if [[ -n $generations ]]; then
    awk -F- '$3 != NR { exit 1 }' <<< "$generations" || stable_error "the signed Stable generation sequence has a gap or a duplicate"
    tac <<< "$generations"
  elif grep -qxF "$(index_file)" <<< "$names"; then
    stable_error "the Stable client index has no signed generation"
  fi
}

stable_previous() {
  awk -v suffix="-$1.gpg" 'NR > 1 && substr($0, length($0)-length(suffix)+1) == suffix {print; exit}' <<< "$generations"
}

stable_record() {
  local dir=$1 expected=$2
  local sha core libdesk extra
  read -r sha core libdesk extra < "$dir/coordinated-release"
  [[ $sha == "$expected" && $sha =~ ^[a-f0-9]{40}$ &&
     $core =~ ^[0-9]{4}\.[0-9]{1,2}\.[0-9]+$ && $libdesk =~ ^[0-9]{4}\.[0-9]{1,2}\.[0-9]+$ && -z $extra ]] ||
    stable_error "the signed record is for ${sha:-no coordinated commit}, expected $expected"
  sed -n '2p' "$dir/coordinated-release" |
    jq -e --arg repository "$kind/$early" '
       select(.repository == $repository and (.run | test("^[1-9][0-9]*$"))) | .packages' > "$dir/tested-files.json" ||
    stable_error "the signed record has no tested package list for $kind/$early"
}

# The record in a core release that Early served the tested set of a commit.
stable_open() {
  local tag=$1 dir=$2 commit=$3 core
  mkdir -p "$dir"
  gh release download "$tag" -R "$repo" -D "$dir" -p "set-$system.gpg"
  signed --output "$dir/coordinated-release" --decrypt "$dir/set-$system.gpg" || stable_error "invalid signature on $tag/set-$system.gpg"
  stable_record "$dir" "$commit"
  read -r _ core _ < "$dir/coordinated-release"
  [[ v$core == "$tag" ]] || stable_error "$tag/set-$system.gpg records v$core"
}

# Before an all-system promotion, verify that every Early repository served the same package run.
# Records are signed and installed only once; the matrix may then promote each repository independently.
stable_ready() (
  local target=$1 system=all refs tag work names kind early run libdesk
  local expected_run= expected_libdesk= digest records='{}'
  [[ $target =~ ^[a-f0-9]{40}$ ]] || stable_error "supply the full commit SHA"
  refs=$(git ls-remote --tags origin 'refs/tags/v[0-9]*')
  tag=$(awk -v sha="$target" '$1 == sha { sub("^refs/tags/", "", $2); sub(/\^\{\}$/, "", $2); print $2 }' <<< "$refs" | sort -u)
  [[ -n $tag && $tag != *$'\n'* ]] || stable_error "$target does not have exactly one core version tag"
  work=$(mktemp -d)
  trap 'rm -rf "$work"' EXIT
  names=$(stable_assets "$tag")
  for system in arch ubuntu debian; do
    case $system in
      arch) kind=arch early=repo ;;
      ubuntu) kind=apt early=repo ;;
      debian) kind=apt early=debian ;;
    esac
    grep -qxF "set-$system.gpg" <<< "$names" || stable_error "Early never published $target on this system"
    stable_open "$tag" "$work/$system" "$target"
    read -r _ _ libdesk < "$work/$system/coordinated-release"
    run=$(sed -n '2p' "$work/$system/coordinated-release" |
      jq -er 'select((.packages | type) == "array" and (.packages | length) > 0) | .run') ||
      stable_error "the signed record has no package run"
    digest=$(sha256sum < "$work/$system/coordinated-release")
    records=$(jq -c --arg system "$system" --arg digest "${digest%% *}" '. + {($system): $digest}' <<< "$records")
    if [[ -z $expected_run ]]; then
      expected_run=$run expected_libdesk=$libdesk
    else
      [[ $run == "$expected_run" && $libdesk == "$expected_libdesk" ]] ||
        stable_error "incoherent Early set: $tag $libdesk run $run, expected $tag $expected_libdesk run $expected_run"
    fi
  done
  jq -cn --arg tag "$tag" --arg libdesk "$expected_libdesk" --arg run "$expected_run" --argjson records "$records" \
    '{tag: $tag, libdesk: $libdesk, run: $run, records: $records}'
)

# A matrix job must use the receipt bytes the all-system preflight verified, even when its
# signed Stable generation already names this commit. Never silently treat mixed history as success.
stable_expected_record() {
  [[ -n ${STABLE_EXPECTED_SET:-} ]] || return 0
  local dir=$1 core libdesk run expected digest
  read -r _ core libdesk < "$dir/coordinated-release"
  run=$(sed -n '2p' "$dir/coordinated-release" | jq -er '.run') ||
    stable_error "the signed record has no package run"
  expected=$(jq -er --arg system "$system" --arg tag "v$core" --arg libdesk "$libdesk" --arg run "$run" '
    select(.tag == $tag and .libdesk == $libdesk and .run == $run) | .records[$system] |
    select(test("^[a-f0-9]{64}$"))' <<< "$STABLE_EXPECTED_SET") ||
    stable_error "the signed record differs from the coherent Early proof (version or package run)"
  digest=$(sha256sum < "$dir/coordinated-release")
  [[ ${digest%% *} == "$expected" ]] ||
    stable_error "the signed record differs from the coherent Early proof (record bytes)"
}

# Early serves a tested set whose record is missing: a run ended between the two.
stable_unrecorded() {
  local core system names
  [[ $(sed -n '2p' "$1/coordinated-release") == *'"packages"'* ]] || return 1
  read -r _ core _ < "$1/coordinated-release"
  system=$(stable_system "$release")
  names=$(stable_assets "v$core") || exit 1
  ! grep -qxF "set-$system.gpg" <<< "$names"
}

# Called only after repo-publish ended well for the set: the signature says that Early served exactly these files.
stable_publish_record() {
  local early=$release system name tag=v$RELEASE_CORE work names libdesk
  : "${RELEASE_FILES:?}"
  [[ ${PUBLISH:-true} == true ]] || return 0
  system=$(stable_system "$early")
  name=set-$system.gpg
  work=$(mktemp -d)
  # shellcheck source=tools/publish-lock.sh
  source "$here/publish-lock.sh"
  # shellcheck source=tools/release-assets.sh
  source "$here/release-assets.sh"
  trap "publish_unlock; rm -rf $(printf '%q' "$work")" EXIT
  publish_lock "repo-$kind-$early"
  names=$(stable_assets "$tag")
  if grep -qxF "$name" <<< "$names"; then
    stable_open "$tag" "$work" "$RELEASE_COMMIT"
    read -r _ _ libdesk < "$work/coordinated-release"
    [[ $libdesk == "$RELEASE_LIBDESK" ]] && cmp -s <(jq -S . "$RELEASE_FILES") <(jq -S . "$work/tested-files.json") ||
      stable_error "$tag/$name records another set"
    return
  fi
  record_coordinated "$work" "$RELEASE_COMMIT $RELEASE_CORE $RELEASE_LIBDESK"
  sign "$work/$name" < "$work/coordinated-release"
  release_assets "$tag" "$work/$name"
}

stable_read() {
  local generation=$1 dir=$2 stem seq sha
  stem=${generation#index-$kind-}
  seq=${stem%%-*}
  sha=${stem#*-}
  sha=${sha%.gpg}
  mkdir -p "$dir"
  gh release download "$release" -R "$repo" -D "$dir" -p "$generation"
  signed --output "$dir/index.tar" --decrypt "$dir/$generation" || stable_error "invalid signature on $generation"
  local files
  read -ra files <<< "$(client_files)"
  tar -xf "$dir/index.tar" -C "$dir" --no-same-owner "${files[@]}" coordinated-release stable-generation
  [[ $(cat "$dir/stable-generation") == "$release $kind $seq" ]] || stable_error "wrong repository or generation in $generation"
  stable_record "$dir" "$sha"
  "$here/repo-check.py" "$kind" "$dir/$(index_file)" --verify-exact "$dir/tested-files.json"
}

stable_packages() {
  local dir=$1 tag=$2 name patterns=() names
  names=$(jq -er '.[].file' "$dir/tested-files.json")
  while IFS= read -r name; do patterns+=(-p "$name"); done <<< "$names"
  gh release download "$tag" -R "$repo" -D "$dir" "${patterns[@]}"
  "$here/repo-check.py" "$kind" "$dir" --verify-files "$dir/tested-files.json"
}

# The set-<system>-* packages of a core release: the files of the signed list and no other.
stable_set() {
  local dir=$1 tag=$2 file
  gh release download "$tag" -R "$repo" -D "$dir" -p "set-$system-*" || stable_error "cannot fetch the tested set from $tag"
  for file in "$dir/set-$system-"*; do mv "$file" "$dir/${file##*/set-"$system"-}"; done
  "$here/repo-check.py" "$kind" "$dir" --verify-files "$dir/tested-files.json"
}

# Unsigned, so that a check without the secret key reads the set as an index.
stable_index() {
  if [[ $kind == arch ]]; then
    repo-add "$1/$(index_file)" "$1"/*.pkg.tar.zst > /dev/null
  else
    (cd "$1" && dpkg-scanpackages --multiversion . /dev/null > "$(index_file)")
  fi
}

stable_live() {
  local dir=$1 file patterns=()
  rm -rf "$work/live"
  mkdir "$work/live"
  for file in $(client_files); do patterns+=(-p "$file"); done
  gh release download "$release" -R "$repo" -D "$work/live" "${patterns[@]}" 2> /dev/null || return 1
  for file in $(client_files); do cmp -s "$dir/$file" "$work/live/$file" || return 1; done
}

stable_serve() {
  local dir=$1 file indexes=()
  for file in $(client_files); do indexes+=("$dir/$file"); done
  gh release upload "$release" -R "$repo" --clobber "${indexes[@]}"
  stable_live "$dir" || stable_error "the uploaded index differs from its signed generation"
}

stable_change() {
  local target=$1 early=$release source current= seq=0 last file core refs tag names
  local system exact=true work generations newest e2e=
  system=$(stable_system "$early")
  [[ $target =~ ^[a-f0-9]{40}$ ]] || stable_error "supply the full commit SHA"
  if [[ $mode == --promote ]]; then
    e2e=$("$here/stable-e2e.sh" "$target") || e2e=
  fi

  work=$(mktemp -d)
  out=$work/repo-out
  mkdir "$out" "$out.base" "$out.whole"
  source=$work/source
  # shellcheck source=tools/publish-lock.sh
  source "$here/publish-lock.sh"
  # shellcheck source=tools/release-assets.sh
  source "$here/release-assets.sh"
  trap "publish_unlock; rm -rf $(printf '%q' "$work")" EXIT
  if [[ ${PUBLISH:-true} == true ]]; then publish_lock "repo-$kind-$early"; fi
  release=stable
  [[ $system != debian ]] || release=stable-debian
  generations=$(stable_generations)
  newest=${generations%%$'\n'*}
  if [[ -n $newest ]]; then
    stable_read "$newest" "$out.base"
    read -r current _ _ < "$out.base/coordinated-release"
    seq=$(awk '{print $3}' "$out.base/stable-generation")
    if [[ $mode == --promote && $current != "$target" ]]; then
      git cat-file -e "$current^{commit}" 2> /dev/null || git fetch origin "$current"
      git cat-file -e "$target^{commit}" 2> /dev/null || git fetch origin "$target"
      git merge-base --is-ancestor "$current" "$target" || stable_error "Stable is on $current; promotion cannot move it to $target"
    fi
    if [[ $current == "$target" ]]; then
      if [[ $mode == --promote ]]; then stable_expected_record "$out.base"; fi
      if ! stable_live "$out.base"; then
        if [[ $mode == --rollback && -z $(stable_previous "$target") ]]; then
          stable_error "$target has not finished publishing to Stable"
        fi
        stable_packages "$out.base" "$release"
        if [[ ${PUBLISH:-true} == true ]]; then stable_serve "$out.base"; fi
      fi
      echo "$system: Stable already has $target"
      return
    fi
  fi

  if [[ $mode == --rollback ]]; then
    last=$(stable_previous "$target")
    [[ -n $last ]] || stable_error "$target was never Stable on this system"
    stable_read "$last" "$source"
    read -r _ core _ < "$source/coordinated-release"
    stable_set "$source" "v$core"
  else
    [[ -n $e2e ]] || stable_error "no passed complete E2E run for $target"
    echo "$system: complete E2E run $e2e passed for $target"
    refs=$(git ls-remote --tags origin 'refs/tags/v[0-9]*')
    tag=$(awk -v sha="$target" '$1 == sha { sub("^refs/tags/", "", $2); sub(/\^\{\}$/, "", $2); print $2 }' <<< "$refs" | sort -u)
    [[ $tag != *$'\n'* ]] || stable_error "$target has more than one version tag: ${tag//$'\n'/ }"
    names=
    if [[ -n $tag ]]; then names=$(stable_assets "$tag"); fi
    grep -qxF "set-$system.gpg" <<< "$names" || stable_error "Early never published $target on this system"
    stable_open "$tag" "$source" "$target"
    stable_expected_record "$source"
    stable_set "$source" "$tag"
    stable_index "$source"
    if [[ -n $current ]]; then
      "$here/repo-check.py" "$kind" "$source/$(index_file)" --no-downgrade "$out.base/$(index_file)"
    fi
  fi
  "$here/repo-check.py" "$kind" "$source/$(index_file)" --include-debug
  if [[ ${PUBLISH:-true} != true ]]; then
    echo "$system: verified $target for ${mode#--}"
    return
  fi

  if [[ -n $newest ]] && ! stable_live "$out.base"; then
    stable_packages "$out.base" "$release"
    stable_serve "$out.base"
  fi

  local exact_base=$out.base
  out=$work/exact
  mkdir "$out" "$out.base"
  [[ $kind != apt ]] || touch "$out.base/Packages"
  src=$source coordinated=$target
  "merge_$kind"
  "$here/repo-check.py" "$kind" "$out/$(index_file)" --verify-exact "$source/tested-files.json"
  "$here/repo-check.py" "$kind" "$out/$(index_file)" --include-debug
  rm -r "$out.base"
  mv "$exact_base" "$out.base"
  if [[ -z $newest ]] && ! gh release view "$release" -R "$repo" > /dev/null 2>&1; then
    gh release create "$release" -R "$repo" --latest=false --title "Stable package repository ($release)" ||
      gh release view "$release" -R "$repo" > /dev/null
  fi
  prune

  local packages
  shopt -s nullglob
  packages=("$out"/*.deb "$out"/*.pkg.tar.zst)
  release_assets "$release" "${packages[@]}" "$out"/*.pkg.tar.zst.sig

  seq=$((seq + 1))
  cp "$source/coordinated-release" "$out/coordinated-release"
  printf '%s %s %s\n' "$release" "$kind" "$seq" > "$out/stable-generation"
  file=$work/index-$kind-$seq-$target.gpg
  pack_index "$out" "$file" "$(client_files) stable-generation"
  release_assets "$release" "$file"
  stable_serve "$out"
  echo "$system: Stable now has $target"
}
