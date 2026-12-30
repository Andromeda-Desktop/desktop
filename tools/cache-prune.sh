#!/usr/bin/env bash
# Keeps the newest of each ccache-* and rust-pkg-* cache on main and deletes the older ones: the repo's caches share
# 10 GiB, and a restore takes the newest only. Keys: ccache-<name>-<run id>, rust-pkg-<distro>-<env>-<lock>.
#   tools/cache-prune.sh [--dry-run]
# Env: GH_TOKEN with actions: write, GITHUB_REPOSITORY.
set -euo pipefail
repo=${GITHUB_REPOSITORY:?}
old=$({
  gh api --paginate "repos/$repo/actions/caches?key=ccache-&ref=refs/heads/main&per_page=100" --jq '.actions_caches[]'
  gh api --paginate "repos/$repo/actions/caches?key=rust-pkg-&ref=refs/heads/main&per_page=100" --jq '.actions_caches[]'
} | jq -rs '
  map(
    if (.key | test("^ccache-.*-[0-9]+$")) then { group: (.key | sub("-[0-9]+$"; "")), c: . }
    elif (.key | test("^rust-pkg-.+-[0-9a-f]{16}-[0-9a-f]{16}$")) then { group: (.key | sub("-[0-9a-f]{16}-[0-9a-f]{16}$"; "")), c: . }
    else empty end
  )
  | group_by(.group)[]
  | sort_by(.c.created_at, .c.id)
  | .[:-1][]
  | "\(.c.id) \(.c.key) \(.c.size_in_bytes / 1000000 | floor) MB"')
while read -r id what; do
  [[ -n $id ]] || continue
  echo "older copy: $what"
  # A cache that GitHub evicted in the meantime is gone, as wanted.
  [[ ${1:-} == --dry-run ]] || gh api -X DELETE "repos/$repo/actions/caches/$id" --silent || echo "::warning::not deleted: $what"
done <<< "$old"
