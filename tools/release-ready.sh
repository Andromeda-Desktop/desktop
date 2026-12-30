#!/usr/bin/env bash
# Prints the commit of main that is due for an automatic release, or nothing (the reasons on stderr); an error fails it.
# It is the newest commit whose packages are built (check-packages.yml), on which every check workflow of main has
# passed, and which changed shipped files since the last release tag. It need not be main's head: a check that has
# started runs to its end (cancel-in-progress is off on main), so a later merge does not push a release back.
# A check whose paths a push does not touch does not run on it: its newest run on an earlier commit speaks for it.
# release.yml asks on each check that ends on main, so the last check to pass starts the release.
#   tools/release-ready.sh
#   tools/release-ready.sh --changed OLD NEW    succeeds when shipped files differ between two commits
set -euo pipefail
cd "$(dirname "$0")/.."
changed() {
  ! git diff --quiet "$1" "$2" -- . ':!*.md' ':!docs' ':!.github' ':!tools/release-ready.sh'
}
if [[ ${1:-} == --changed ]]; then
  changed "$2" "$3"
  exit
fi
say() { echo "release-ready: $*" >&2; }
head=$(git ls-remote origin refs/heads/main | cut -f1)
last=$(git describe --tags --abbrev=0 --match 'v[0-9]*' "$head")
commits=$(git rev-list --first-parent "$head" | jq -R . | jq -s 'to_entries | map({(.value): .key}) | add')
names=$(sed -n 's/^name: \(check-.*\)$/"\1"/p' .github/workflows/*.yml | jq -s .)
# .age: how many commits the run's commit lies behind the head.
runs=$(gh run list --branch main --event push --limit 300 --json databaseId,workflowName,status,conclusion,headSha,createdAt |
  jq --argjson names "$names" --slurpfile commits <(echo "$commits") \
    '[.[] | select(.workflowName | IN($names[])) | .age = $commits[0][.headSha] | select(.age != null)]')
retry_superseded=true
for sha in $(jq -r '[.[] | select(.workflowName == "check-packages" and .status == "completed" and .conclusion == "success")]
  | sort_by(.age) | unique_by(.age) | .[].headSha' <<< "$runs"); do
  if git merge-base --is-ancestor "$sha" "$last" || ! changed "$last" "$sha"; then
    say "nothing shipped changed between $last and ${sha:0:10}"
    exit 0
  fi
  speaking=$(jq --argjson age "$(jq --arg sha "$sha" '.[$sha]' <<< "$commits")" \
    '[.[] | select(.age >= $age)] | group_by(.workflowName) | map(min_by([.age, -(.createdAt | fromdate)]))' <<< "$runs")
  # Mark a started retry in both views; an older candidate may inherit the same run.
  requeue() {
    local id=$1
    shift
    if [[ $(tools/rerun-unacquired.sh "$id" "$@") == rerun ]]; then
      speaking=$(jq --argjson id "$id" 'map(if .databaseId == $id then .status = "requeued" else . end)' <<< "$speaking")
      runs=$(jq --argjson id "$id" 'map(if .databaseId == $id then .status = "requeued" else . end)' <<< "$runs")
    fi
  }
  # Distinguish a real failure from a check that never acquired a runner before spending the cancelled-check retry slot.
  for id in $(jq -r '.[] | select(.status == "completed" and .conclusion != "success" and .conclusion != "cancelled")
    | .databaseId' <<< "$speaking"); do
    requeue "$id"
  done
  if [[ $retry_superseded == true ]] && jq -e 'all(.[]; .status != "completed" or .conclusion == "success"
    or .conclusion == "cancelled")' <<< "$speaking" > /dev/null; then
    for id in $(jq -r '.[] | select(.status == "completed" and .conclusion == "cancelled") | .databaseId' <<< "$speaking"); do
      requeue "$id" --superseded
    done
    # A cancellation that actually started is not retried and leaves this candidate blocked, so a viable older one may try.
    if jq -e 'all(.[]; .status != "completed" or .conclusion == "success")' <<< "$speaking" > /dev/null; then
      retry_superseded=false
    fi
  fi
  left=$(jq -r '[.[] | select(.status != "completed" or .conclusion != "success")
    | "\(.workflowName) \(if .status == "completed" then .conclusion else .status end)"] | join(", ")' <<< "$speaking")
  if [[ -z $left ]]; then
    say "$sha passed every check and changed since $last"
    echo "$sha"
    exit 0
  fi
  say "${sha:0:10}: $left"
done
say "no commit is due"
