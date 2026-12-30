stable_error() {
  echo "::error::$system: $*" >&2
  exit 1
}

stable_generations() {
  local id names generations
  if ! id=$(gh api "repos/$repo/releases/tags/$release" -q .id 2>&1); then
    [[ $id == *'(HTTP 404)'* ]] || stable_error "$id"
    return 0
  fi
  names=$(gh api --paginate "repos/$repo/releases/$id/assets?per_page=100" -q '.[] | select(.state != "starter") | .name') || return 1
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
    stable_error "the signed index is for ${sha:-no coordinated commit}, expected $expected"
  sed -n '2p' "$dir/coordinated-release" |
    jq -e --arg repository "$kind/$early" '
       select(.repository == $repository and (.run | test("^[1-9][0-9]*$"))) | .packages' > "$dir/tested-files.json" ||
    stable_error "the signed index has no tested package list for $kind/$early"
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
  local dir=$1 tag=$2 prefix=${3:-} name patterns=() names
  names=$(jq -er '.[].file' "$dir/tested-files.json")
  while IFS= read -r name; do patterns+=(-p "$prefix$name"); done <<< "$names"
  gh release download "$tag" -R "$repo" -D "$dir" "${patterns[@]}"
  if [[ -n $prefix ]]; then
    while IFS= read -r name; do mv "$dir/$prefix$name" "$dir/$name"; done <<< "$names"
  fi
  "$here/repo-check.py" "$kind" "$dir" --verify-files "$dir/tested-files.json"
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
  local target=$1 early=$release source current= seq=0 last archive prefix file core
  local system=ubuntu exact=true work generations newest e2e=
  case $kind:$early in
    arch:repo) system=arch ;;
    apt:repo) ;;
    apt:debian) system=debian ;;
    *) stable_error "unknown Early repository $kind/$early" ;;
  esac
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
    stable_packages "$source" "v$core" "stable-$system-"
  else
    [[ -n $e2e ]] || stable_error "no passed complete E2E run for $target"
    echo "$system: complete E2E run $e2e passed for $target"
    release=$early
    fetch_index "$source" true
    stable_record "$source" "$target"
    "$here/repo-check.py" "$kind" "$source/$(index_file)" --verify-latest "$source/tested-files.json"
    stable_packages "$source" "$early"
    read -r _ core _ < "$source/coordinated-release"
    release=stable
    [[ $system != debian ]] || release=stable-debian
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

  local packages archived=()
  shopt -s nullglob
  packages=("$out"/*.deb "$out"/*.pkg.tar.zst)
  archive=v$core prefix=stable-$system-
  mkdir "$work/archive"
  for file in "${packages[@]}"; do
    ln "$file" "$work/archive/$prefix${file##*/}"
    archived+=("$work/archive/$prefix${file##*/}")
  done
  release_assets "$archive" "${archived[@]}"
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
