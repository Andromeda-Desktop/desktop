#!/usr/bin/env bash
set -euo pipefail
repo=${GITHUB_REPOSITORY:?}
sha=$1
[[ $sha =~ ^[a-f0-9]{40}$ ]]
api=repos/$repo/actions
proof=e2e-complete-$sha
ids=$(gh api --paginate "$api/artifacts?name=$proof&per_page=100" \
  -q '.artifacts[] | select(.expired == false) | .workflow_run.id')
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
for id in $ids; do
  [[ $id =~ ^[1-9][0-9]*$ ]] || continue
  attempt=$(gh api "$api/runs/$id" | jq -er --arg repo "$repo" '
    select(.event == "workflow_dispatch" and .repository.full_name == $repo and .head_repository.full_name == $repo
      and .head_branch == "main" and .path == ".github/workflows/e2e.yml"
      and .status == "completed" and .conclusion == "success") | .run_attempt') || continue
  rm -f "$work/e2e-complete"
  if gh run download "$id" -R "$repo" -n "$proof" -D "$work" &&
    [[ $(cat "$work/e2e-complete") == "$sha $attempt" ]]; then
    echo "$id"
    exit 0
  fi
done
exit 1
