#!/usr/bin/env bash
# Whether main's commit SHA is due for an automatic release: it prints "ready" when due, else nothing (the reason on
# stderr); an error fails it. It is due when it is main's head, the newest run of every check workflow on main has passed,
# and shipped files changed since the last release tag. release.yml asks on each check that ends on main, so the last
# check to pass starts the release.
#   tools/release-ready.sh SHA
set -euo pipefail
sha=$1
cd "$(dirname "$0")/.."
no() {
  echo "release-ready: $*" >&2
  exit 0
}
head=$(git ls-remote origin refs/heads/main | cut -f1)
[[ $head == "$sha" ]] || no "$sha is not main's head $head"
last=$(git describe --tags --abbrev=0 --match 'v[0-9]*' "$sha")
! git diff --quiet "$last" "$sha" -- . ':!*.md' ':!docs' ':!.github' ':!tools/release-ready.sh' \
  || no "nothing shipped changed since $last"
# A check whose paths a push does not touch does not run on it: its newest run on main speaks for the head.
runs=$(gh run list --branch main --event push --limit 300 --json databaseId,attempt,workflowName,status,conclusion,headSha,createdAt |
  jq --argjson names "$(sed -n 's/^name: \(check-.*\)$/"\1"/p' .github/workflows/*.yml | jq -s .)" \
    '[.[] | select(.workflowName | IN($names[]))] | group_by(.workflowName) | map(max_by(.createdAt))')
[[ $(jq --arg sha "$sha" 'map(select(.headSha == $sha)) | length' <<< "$runs") -gt 0 ]] || no "no check ran on $sha"
# A check whose failed jobs never got a runner runs again; the re-run's end is a check run that ends on main, so it
# asks again.
for id in $(jq -r '.[] | select(.status == "completed" and .conclusion != "success" and .attempt < 3) | .databaseId' <<< "$runs"); do
  if [[ $(tools/rerun-unacquired.sh "$id") == rerun ]]; then
    runs=$(jq --argjson id "$id" 'map(if .databaseId == $id then .status = "requeued" else . end)' <<< "$runs")
  fi
done
pending=$(jq -r '[.[] | select(.status != "completed") | .workflowName] | join(" ")' <<< "$runs")
[[ -z $pending ]] || no "waiting for $pending"
failed=$(jq -r '[.[] | select(.conclusion != "success") | "\(.workflowName) \(.conclusion)"] | join(", ")' <<< "$runs")
[[ -z $failed ]] || no "$failed"
echo "release-ready: $sha passed every check and changed since $last" >&2
echo ready
