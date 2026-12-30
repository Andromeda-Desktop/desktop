#!/usr/bin/env bash
set -euo pipefail
repo=${GITHUB_REPOSITORY:?}
sha=$1
[[ $sha =~ ^[a-f0-9]{40}$ ]]
api=repos/$repo/actions

proofs=$(gh api --paginate "$api/artifacts?name=e2e-complete-$sha&per_page=100" \
  -q '.artifacts[] | select(.expired == false) | .workflow_run.id')
for id in $proofs; do
  if gh api "$api/runs/$id" | jq -e --arg repo "$repo" --arg sha "$sha" '
      .event == "workflow_dispatch" and .repository.full_name == $repo and .head_repository.full_name == $repo and
      .status == "completed" and ((.path == ".github/workflows/e2e.yml" and .head_sha == $sha and .conclusion == "success") or
        (.path == ".github/workflows/promote-stable.yml" and .head_branch == "main"))' > /dev/null; then
    echo "$id"
    exit 0
  fi
done

# The first shard's E2E step log records the NAMES input for runs without a proof artifact.
runs=$(gh api --paginate "$api/workflows/e2e.yml/runs?head_sha=$sha&event=workflow_dispatch&status=success&per_page=100" \
  -q ".workflow_runs[] | select(.head_repository.full_name == \"$repo\") | .id")
for id in $runs; do
  job=$(gh api --paginate "$api/runs/$id/jobs?per_page=100" \
    -q '.jobs[] | select(.conclusion == "success" and (.name | test("^e2e \\(1/[12348]\\)$"))) | .id')
  [[ $job =~ ^[0-9]+$ ]] || continue
  if gh api --allow-escape-sequences "$api/jobs/$job/logs" 2> /dev/null | awk '
    { gsub(/\033\[[0-9;]*m|\r/, "") }
    /##\[group\]Run UBUNTU_BUILD_CPUS=/ { step = 1 }
    step && /[[:blank:]]NAMES:[[:blank:]]*$/ { empty = 1 }
    /##\[endgroup\]/ { step = 0 }
    END { exit !empty }'; then
    echo "$id"
    exit 0
  fi
done
