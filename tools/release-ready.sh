#!/usr/bin/env bash
# Prints the newest tested package run per system and its blocking checks.
set -euo pipefail
cd "$(dirname "$0")/.."

changed() {
  ! git diff --quiet "$1" "$2" -- . ':!*.md' ':!docs' ':!.github' ':!justfile' ':!tools/tests' \
    ':!tools/release-ready.sh' ':!tools/rerun-unacquired.sh' ':!tools/publish-lock.sh' ':!tools/release-coordinated.sh' ':!tools/release-assets.sh' \
    ':!tools/repo-publish.sh' ':!tools/repo-check.py' ':!tools/repo-stable.sh' ':!tools/freeze-stable.sh' ':!tools/stable-e2e.sh'
}
if [[ ${1:-} == --changed ]]; then
  changed "$2" "$3"
  exit
fi

# GitHub refuses a release job's tag on a commit whose workflow files differ from main's.
taggable() {
  [[ -n $(git tag --points-at "$1" --list 'v[0-9]*') ]] || git diff --quiet "$1" "$head" -- .github/workflows
}

branch=${1:-main}
head=$(git rev-parse HEAD)
repo=${GITHUB_REPOSITORY:?}
commits=$(git rev-list --first-parent "$head" | jq -Rn '[inputs] | to_entries | map({(.value): .key}) | add')
names=$(sed -n 's/^name: //p' .github/workflows/check-*.yml | jq -Rn '[inputs]')
runs=$(gh run list --branch main --event push --limit 300 --json databaseId,workflowName,status,conclusion,headSha,createdAt)
if [[ ${MANUAL:-false} == true ]]; then
  manual=$(gh run list --branch "$branch" --event workflow_dispatch --workflow check-packages.yml --limit 30 \
    --json databaseId,workflowName,status,conclusion,headSha,createdAt)
  runs=$(jq -s 'add' <<< "$runs"$'\n'"$manual")
fi
if [[ $branch != main ]]; then
  staged=$(gh run list --branch "$branch" --event push --limit 100 --json databaseId,workflowName,status,conclusion,headSha,createdAt)
  runs=$(jq -s 'add' <<< "$runs"$'\n'"$staged")
fi
# The history is longer than one argument may be.
runs=$(jq --argjson names "$names" --slurpfile commits <(echo "$commits") '
  [.[] | select(.workflowName | IN($names[])) | .age = $commits[0][.headSha] | select(.age != null)]' <<< "$runs")

declare -A job_cache check_cache
jobs_for() {
  local id=$1 pages
  if [[ ! -v job_cache[$id] ]]; then
    pages=$(gh api --paginate --slurp "repos/$repo/actions/runs/$id/jobs?filter=all&per_page=100") || return 1
    job_cache[$id]=$(jq 'map(.jobs[]) | group_by(.name) | map(max_by(.id))' <<< "$pages") || return 1
  fi
  jobs=${job_cache[$id]}
}

check_jobs() {
  local id=$1 name=$2 status=$3 conclusion=$4 again=() key
  # A newer push took it out of the queue: it runs again for one commit only, the newest with tested packages that no
  # failure holds back.
  if [[ $conclusion == cancelled && $retry == true && -n $install && " ${problems[*]}" != *' failed|'* ]]; then
    again=(--superseded)
  fi
  key=$id${again[*]}
  if [[ ! -v check_cache[$key] ]]; then
    if [[ $status != completed ]]; then
      check_cache[$key]="waiting|$name ($status)"
    elif [[ $conclusion == success ]]; then
      check_cache[$key]=''
    elif [[ $conclusion == cancelled && ${#again[@]} == 0 ]]; then
      check_cache[$key]="waiting|$name (cancelled)"
    elif [[ ${PUBLISH:-true} == true &&
      $(tools/rerun-unacquired.sh "$id" "${again[@]}") == rerun ]]; then
      check_cache[$key]="waiting|$name (requeued)"
    else
      jobs_for "$id" || return 1
      check_cache[$key]=$(jq -r --arg name "$name" --arg conclusion "$conclusion" '
        [.[] | select(.status == "completed" and (.conclusion | IN("success", "skipped") | not)) |
          "failed|\($name) / \(.name) (\(.conclusion))"] |
        if length == 0 then ["failed|\($name) (\($conclusion))"] else . end | .[]' <<< "$jobs") || return 1
    fi
  fi
  [[ -z ${check_cache[$key]} ]] || problems+=("${check_cache[$key]}")
}

package_runs=$(jq -r '[.[] | select(.workflowName == "check-packages")] | sort_by(.age, -(.databaseId)) |
  .[] | [.headSha, .databaseId, .age, .status] | @tsv' <<< "$runs")
for system in arch ubuntu debian; do
  kind=apt release=repo
  case $system in
    arch) kind=arch ;;
    debian) release=debian ;;
  esac
  if ! index=$(tools/repo-publish.sh "$kind" "$release" --status); then
    jq -cn --arg system "$system" '{system: $system, failed: "read signed index"}'
    continue
  fi
  read -r last _ _ <<< "$index"
  # Another publisher can tag a commit that is newer than this checkout.
  [[ -z $last ]] || git cat-file -e "$last^{commit}" 2> /dev/null || git fetch --quiet origin "$last"
  repair=false
  [[ $index != *$'\n'recover ]] || repair=true
  failed= waiting= selected= selected_sha= receipt= retry=true
  while IFS=$'\t' read -r sha id age status; do
    [[ -n $sha ]] || continue
    if [[ -n $last ]]; then
      if [[ $sha == "$last" && $repair == true ]]; then
        :
      elif git merge-base --is-ancestor "$sha" "$last" || ! changed "$last" "$sha"; then
        continue
      fi
    fi
    if [[ ${PUBLISH:-true} == true ]] && ! taggable "$sha"; then
      waiting=${waiting:+"$waiting; "}"${sha:0:10} other workflow files than $branch"
      continue
    fi
    if ! jobs_for "$id"; then
      failed=${failed:-"check-packages run $id (could not read jobs)"}
      continue
    fi
    plan=$(jq -r '.[] | select(.name == "plan release") | .conclusion // ""' <<< "$jobs")
    install=$(jq -r --arg name "install-$system / install" '
      (map(select(.name == "plan release")) | first | .id // 0) as $plan |
      .[] | select(.name == $name and .id >= $plan and .conclusion == "success") | .check_run_url | split("/") | last' <<< "$jobs")
    problems=()
    if [[ -z $install ]]; then
      # Plans without a release skip every build; pre-split runs do not have a tested-artifact receipt.
      if ! jq -e 'any(.name == "plan release")' <<< "$jobs" > /dev/null; then continue; fi
      if [[ $status == completed && -z $plan ]]; then continue; fi
      blockers=$(jq -r --arg system "$system" '
        .[] | select(.name == "plan release" or .name == ("install-" + $system + " / install") or
          (.name | test("^(apps|core)-" + $system + "($| /)"))) |
        if .status != "completed" then "waiting|check-packages / \(.name) (\(.status))"
        elif (.conclusion | IN("success", "skipped") | not) then "failed|check-packages / \(.name) (\(.conclusion))"
        else empty end' <<< "$jobs")
      if [[ -n $blockers ]]; then
        problems+=("$blockers")
      elif [[ $status != completed ]]; then
        problems+=("waiting|check-packages / install-$system ($status)")
      fi
    fi
    [[ -n $install || ${#problems[@]} != 0 ]] || continue
    speaking=$(jq -r --arg system "$system" --argjson age "$age" '
      [.[] | select(.age >= $age and (.workflowName != "check-packages")) |
        select(.workflowName != "check-arch" or $system == "arch") |
        select(.workflowName != "check-ubuntu" or $system == "ubuntu")] |
      group_by(.workflowName) | map(min_by([.age, -(.databaseId)])) | sort_by(.conclusion == "cancelled") |
      .[] | [.databaseId, .workflowName, .status, (.conclusion // "-")] | join("|")' <<< "$runs")
    while IFS='|' read -r check name state conclusion; do
      [[ -n $check ]] || continue
      check_jobs "$check" "$name" "$state" "$conclusion" || problems+=("failed|$name (could not read jobs)")
    done <<< "$speaking"
    [[ -z $install || " ${problems[*]}" == *' failed|'* ]] || retry=false
    if ((${#problems[@]} == 0)); then
      selected=$id selected_sha=$sha receipt=$install
      break
    fi
    while IFS='|' read -r state reason; do
      case $state in
        failed) failed=${failed:+"$failed; "}"${sha:0:10} $reason" ;;
        waiting) waiting=${waiting:+"$waiting; "}"${sha:0:10} $reason" ;;
      esac
    done <<< "$(printf '%s\n' "${problems[@]}")"
  done <<< "$package_runs"
  jq -cn --arg system "$system" --arg sha "$selected_sha" --arg run "$selected" --arg receipt "$receipt" \
    --arg failed "$failed" --arg waiting "$waiting" \
    '{system: $system, sha: $sha, run: $run, receipt: $receipt, failed: $failed, waiting: $waiting}'
done
