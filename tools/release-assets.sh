# Sourced by publishers that keep existing release assets byte for byte.
release_assets() {
  local tag=$1 id assets file name digest old state
  local missing=()
  shift
  (($#)) || return 0
  local attempt
  for attempt in 1 2; do
    missing=()
    id=$(gh api "repos/$repo/releases/tags/$tag" --jq '.id') || return 1
    assets=$(gh api --paginate --slurp "repos/$repo/releases/$id/assets?per_page=100" | jq 'map(.[]) | INDEX(.name)') || return 1
    for file in "$@"; do
      name=${file##*/}
      old=$(jq -r --arg name "$name" '.[$name] // empty | [.id, (.digest // "-"), (.state // "uploaded")] | @tsv' <<< "$assets") || return 1
      if [[ -z $old ]]; then
        missing+=("$file")
        continue
      fi
      read -r id digest state <<< "$old"
      if [[ $state == starter ]]; then
        gh api -X DELETE "repos/$repo/releases/assets/$id" > /dev/null || return 1
        missing+=("$file")
        continue
      fi
      if [[ $digest == - ]]; then
        digest=$(gh api -H 'Accept: application/octet-stream' "repos/$repo/releases/assets/$id" | sha256sum) || return 1
        digest=sha256:${digest%% *}
      fi
      old=$(sha256sum < "$file") || return 1
      if [[ $digest != "sha256:${old%% *}" ]]; then
        echo "::error::$tag/$name exists with different bytes" >&2
        return 1
      fi
    done
    (("${#missing[@]}")) || return 0
    gh release upload "$tag" -R "$repo" "${missing[@]}" && return 0
    # An overlapping upload can win the name before this one sends it.
    ((attempt == 1)) || return 1
  done
}
