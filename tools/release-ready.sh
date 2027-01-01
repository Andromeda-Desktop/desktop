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
# Query each workflow separately: a busy workflow must not evict sparse checks from the global run history.
declare -A workflows
names=()
runs='[]'
for file in .github/workflows/check-*.yml; do
  name=$(sed -n 's/^name: //p' "$file")
  [[ -n $name && $name != *$'\n'* && ! -v workflows[$name] ]] || { echo "invalid check workflow name: $file" >&2; exit 1; }
  workflows["$name"]=$file
  names+=("$name")
  history=$(gh run list --workflow "$(basename "$file")" --branch main --event push --limit 300 \
    --json databaseId,workflowName,status,conclusion,headSha,createdAt)
  runs=$(jq -s 'add' <<< "$runs"$'\n'"$history")
done
names=$(printf '%s\n' "${names[@]}" | jq -Rn '[inputs]')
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
  [.[] | select(.workflowName | IN($names[])) | .age = $commits[0][.headSha] | select(.age != null)] | unique_by(.databaseId)' <<< "$runs")

# A check from an ancestor is evidence only if its workflow and all its push inputs are unchanged.
# Accept the literal and * / ** path patterns used by these workflows; unknown syntax fails closed.
# Do not infer independence from the absence of a workflow run.
inherits_check() {
  [[ $1 == "$2" ]] && return 0
  git diff --quiet "$1" "$2" -- "$3" || return 1
  python3 - "$1" "$2" "$3" <<'PY'
import re
import subprocess
import sys

before, after, workflow = sys.argv[1:]
lines = subprocess.check_output(["git", "show", f"{after}:{workflow}"], text=True).splitlines()
try:
    on = lines.index("on:") + 1
    on_end = next((i for i in range(on, len(lines))
                   if lines[i].strip() and not lines[i].lstrip().startswith("#")
                   and not lines[i].startswith(" ")), len(lines))
    start = lines.index("  push:", on, on_end) + 1
    end = next((i for i in range(start, len(lines))
                if lines[i].strip() and not lines[i].lstrip().startswith("#")
                and not lines[i].startswith("    ")), len(lines))
    start = lines.index("    paths:", start, end) + 1
except ValueError:
    sys.exit(1)  # no path filter, so the check must run on the selected commit
patterns = []
for line in lines[start:end]:
    if not line.strip() or line.lstrip().startswith("#"):
        continue
    if not line.startswith("      - "):
        if line.startswith("      "):
            sys.exit(1)
        break
    pattern = line[8:].strip()
    if len(pattern) >= 2 and pattern[0] == pattern[-1] and pattern[0] in "\"'":
        pattern = pattern[1:-1]
    excluded = pattern.startswith("!")
    if excluded:
        pattern = pattern[1:]
    if not re.fullmatch(r"[A-Za-z0-9_./*-]+", pattern):
        sys.exit(1)
    # In Actions path filters, * excludes slash and ** includes it, with **/ also matching no directory.
    parts = re.split(r"(\*\*/|\*\*|\*)", pattern)
    regex = "".join({"**/": "(?:.*/)?", "**": ".*", "*": "[^/]*"}.get(p, re.escape(p)) for p in parts)
    patterns.append((re.compile(regex, re.DOTALL), not excluded))
if not patterns or not any(include for _, include in patterns):
    sys.exit(1)
paths = subprocess.check_output(["git", "diff", "--no-renames", "--name-only", "-z", before, after])
changed_paths = paths.decode("utf-8", "surrogateescape").split("\0")
# Local reusable workflows and action directories are part of a check's definition even when
# a push filter omits them. Follow literal local uses transitively; never assume unknown uses safe.
seen = set()

def dependencies(file):
    if file in seen:
        return
    seen.add(file)
    source = subprocess.check_output(["git", "show", f"{after}:{file}"], text=True)
    for line in source.splitlines():
        if line.lstrip().startswith("#"):
            continue
        use = re.match(r"^\s*(?:-\s*)?uses:\s*(.*)$", line)
        if not use:
            if re.search(r"\buses:\s*[\"']?\./", line):
                sys.exit(1)  # unsupported inline local dependency
            continue
        ref = use.group(1).split(" #", 1)[0].strip()
        if len(ref) >= 2 and ref[0] == ref[-1] and ref[0] in "\"'":
            ref = ref[1:-1]
        if not ref or ref.startswith(("$" + "{", "[", "{", ">", "|", "*")):
            sys.exit(1)
        if not ref.startswith("./"):
            continue
        path = ref[2:].rstrip("/")
        if not re.fullmatch(r"[A-Za-z0-9_./-]+", path) or any(p in ("", ".", "..") for p in path.split("/")):
            sys.exit(1)
        if any(p == path or p.startswith(path + "/") for p in changed_paths):
            sys.exit(1)
        if path.startswith(".github/workflows/") and path.endswith((".yml", ".yaml")):
            dependencies(path)
        else:
            for metadata in ("action.yml", "action.yaml"):
                entry = path + "/" + metadata
                exists = subprocess.run(["git", "cat-file", "-e", f"{after}:{entry}"],
                                        stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL).returncode == 0
                if exists:
                    dependencies(entry)
                    break
            else:
                sys.exit(1)

dependencies(workflow)
for path in changed_paths:
    matched = False
    for regex, include in patterns:
        if regex.fullmatch(path):
            matched = include
    if matched:
        sys.exit(1)
PY
}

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
      .[] | [.databaseId, .workflowName, .status, (.conclusion // "-"), .headSha] | join("|")' <<< "$runs")
    unset seen
    declare -A seen=()
    while IFS='|' read -r check name state conclusion check_sha; do
      [[ -n $check ]] || continue
      seen["$name"]=true
      if ! inherits_check "$check_sha" "$sha" "${workflows[$name]}"; then
        problems+=("waiting|$name (no check for changed inputs)")
        continue
      fi
      check_jobs "$check" "$name" "$state" "$conclusion" || problems+=("failed|$name (could not read jobs)")
    done <<< "$speaking"
    while IFS= read -r name; do
      [[ -v seen[$name] ]] || problems+=("waiting|$name (no check evidence)")
    done < <(jq -r --arg system "$system" '.[] | select(. != "check-packages") |
      select(. != "check-arch" or $system == "arch") | select(. != "check-ubuntu" or $system == "ubuntu")' <<< "$names")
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
