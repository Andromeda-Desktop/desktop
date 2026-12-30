#!/usr/bin/env bash
# Keeps the newest of each ccache-* cache on main and deletes the older ones: the repo's caches share 10 GiB, and a
# restore takes the newest only. A key is <name>-<run id>.
#   tools/cache-prune.sh [--dry-run]
# Env: GH_TOKEN with actions: write, GITHUB_REPOSITORY.
set -euo pipefail
repo=${GITHUB_REPOSITORY:?}
old=$(gh api --paginate "repos/$repo/actions/caches?key=ccache-&ref=refs/heads/main&per_page=100" --jq '.actions_caches[]' |
  jq -rs 'map(select(.key | test("^ccache-.*-[0-9]+$"))) | group_by(.key | sub("-[0-9]+$"; ""))[]
    | sort_by(.created_at) | .[:-1][] | "\(.id) \(.key) \(.size_in_bytes / 1000000 | floor) MB"')
while read -r id what; do
  [[ -n $id ]] || continue
  echo "older copy: $what"
  # A cache that GitHub evicted in the meantime is gone, as wanted.
  [[ ${1:-} == --dry-run ]] || gh api -X DELETE "repos/$repo/actions/caches/$id" --silent || echo "::warning::not deleted: $what"
done <<< "$old"
