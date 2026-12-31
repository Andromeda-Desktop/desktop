#!/usr/bin/env bash
set -euo pipefail
tools=$(cd "$(dirname "$0")/.." && pwd)
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
export GIT_AUTHOR_NAME=t GIT_AUTHOR_EMAIL=t@example.invalid GIT_COMMITTER_NAME=t GIT_COMMITTER_EMAIL=t@example.invalid
export FIXTURE=$work PATH=$work/bin:$PATH GITHUB_REPOSITORY=test/desktop PUBLISH=false
mkdir -p "$work/bin" "$work/repo/tools" "$work/repo/.github/workflows"
cat > "$work/bin/gh" <<'GH'
#!/usr/bin/env bash
set -euo pipefail
case "$1 $2" in
  'run list')
    workflow=
    while (($#)); do
      if [[ $1 == --workflow ]]; then workflow=$2; break; fi
      shift
    done
    if [[ -n $workflow && -f $FIXTURE/runs-$workflow ]]; then
      cat "$FIXTURE/runs-$workflow"
    else
      cat "$FIXTURE/runs"
    fi ;;
  'api --paginate')
    id=${!#}
    id=${id#*/runs/}
    jq -s '[{jobs: .}]' "$FIXTURE/jobs-${id%%/*}" ;;
  *) exit 2 ;;
esac
GH
chmod +x "$work/bin/gh"
cd "$work/repo"
cp "$tools/release-ready.sh" tools/
cat > tools/repo-publish.sh <<'INDEX'
#!/usr/bin/env bash
set -euo pipefail
cat "$FIXTURE/index-$1-$2"
INDEX
chmod +x tools/repo-publish.sh
for name in check-packages check-arch check-ubuntu check-tla check-changes; do
  printf 'name: %s\non:\n  push:\n    branches: [main]\n    paths:\n      - "inputs/%s/**"\n      - ".github/workflows/%s.yml"\n' "$name" "$name" "$name" > ".github/workflows/$name.yml"
done
# A sparse check calls a reusable workflow which calls nested composite actions outside its own push paths.
cat >> .github/workflows/check-changes.yml <<'YAML'
jobs:
  common:
    uses: ./.github/workflows/reusable.yml
YAML
cat > .github/workflows/reusable.yml <<'YAML'
name: reusable
on: workflow_call
jobs:
  common:
    runs-on: ubuntu-latest
    steps:
      - uses: ./.github/actions/outer
YAML
mkdir -p .github/actions/outer .github/actions/inner .github/actions/unrelated
cat > .github/actions/outer/action.yml <<'YAML'
name: outer
runs:
  using: composite
  steps:
    - uses: ./.github/actions/inner
YAML
printf 'name: inner\nruns:\n  using: composite\n  steps: []\n' > .github/actions/inner/action.yml
echo old > .github/actions/inner/script.sh
echo unrelated > .github/actions/unrelated/action.yml
git init -q -b main .
commit() { echo "$1" > "$2"; git add -A; git commit -qm "$1"; git rev-parse HEAD; }
# More commits than fit in one argument of a program.
for ((i = 1; i <= 3000; i++)); do
  printf 'commit refs/heads/main\ncommitter t <t@example.invalid> %d +0000\ndata 0\n\n' "$i"
done | git fast-import --quiet
git reset -q
released=$(commit released code)
one=$(commit one code) two=$(commit two code) three=$(commit three code)
reset_indexes() {
  for index in arch-repo apt-repo apt-debian; do echo "$1 2026.1.1 2026.1.1" > "$work/index-$index"; done
}
reset_indexes "$released"
run() {
  jq -cn --argjson id "$1" --arg sha "$2" --arg name "$3" --arg status "$4" --arg conclusion "$5" \
    '{databaseId: $id, headSha: $sha, workflowName: $name, status: $status, conclusion: $conclusion}'
}
job() {
  jq -cn --arg name "$1" --arg conclusion "$2" --argjson id "${3:-10}" '
    {id: $id, name: $name, status: "completed", conclusion: $conclusion, check_run_url: ("checks/" + ($id | tostring))}'
}
packages() {
  local run_id=$1 system
  shift
  {
    job "plan release" success 0
    for system in arch ubuntu debian; do
      if [[ $system == "${1:-}" ]]; then
        case $2 in
          install) job "install-$system / install" failure ;;
          core) job "core-$system / packages" failure; job "install-$system / install" skipped ;;
          apps) job "apps-$system / packages" failure; job "install-$system / install" skipped ;;
        esac
      else
        job "install-$system / install" success "$run_id"
      fi
    done
  } > "$work/jobs-$run_id"
}
checks() {
  run 1 "$one" check-packages completed failure
  run 2 "$one" check-arch completed success
  run 3 "$one" check-ubuntu completed success
  run 4 "$released" check-tla completed "${1:-success}"
  run 20 "$released" check-changes completed success
}
expect() {
  local what=$1 result
  shift
  tools/release-ready.sh > "$work/result"
  if ! jq -se "$@" "$work/result" > /dev/null; then
    echo "FAIL $what"
    cat "$work/result"
    exit 1
  fi
  echo "pass $what"
}

for fault in 'arch install' 'ubuntu core' 'debian apps'; do
  read -r system step <<< "$fault"
  packages 1 "$system" "$step"
  checks | jq -s . > "$work/runs"
  expect "$fault failure is isolated" --arg system "$system" '
    all(.[]; if .system == $system then .run == "" and (.failed | contains($system)) else .run == "1" and .failed == "" end)'
done
packages 1
checks failure | jq -s . > "$work/runs"
job "Model check" failure > "$work/jobs-4"
expect "an inherited shared failure blocks all three and names the job" \
  'all(.[]; .run == "" and (.failed | contains("check-tla / Model check")))'

{ checks; run 5 "$one" check-arch completed failure; } | jq -s . > "$work/runs"
job desktop failure > "$work/jobs-5"
expect "check-arch failure holds only Arch" '.[] | select(.system == "arch") | .run == "" and (.failed | contains("desktop"))'
{ checks; run 6 "$one" check-ubuntu in_progress ""; } | jq -s . > "$work/runs"
expect "running check is a wait" '.[] | select(.system == "ubuntu") | .run == "" and .failed == "" and (.waiting | contains("check-ubuntu"))'

# Missing evidence is a blocker even when packages and every observed other check passed.
checks | jq -s 'map(select(.workflowName != "check-tla"))' > "$work/runs"
expect "an absent required check blocks all three" \
  'all(.[]; .run == "" and (.waiting | contains("check-tla (no check evidence)")))'
# Its sparse historical run may not appear in a global list, but a failed one may not be ignored.
run 4 "$released" check-tla completed failure | jq -s . > "$work/runs-check-tla.yml"
expect "a sparse failed check is found by its own workflow history" \
  'all(.[]; .run == "" and (.failed | contains("check-tla / Model check")))'
run 4 "$released" check-tla completed success | jq -s . > "$work/runs-check-tla.yml"
expect "a sparse passed check is inherited when its inputs did not change" \
  'all(.[]; .run == "1")'
rm "$work/runs-check-tla.yml"

# An inherited green run cannot prove input changes after its commit.
git reset -q --hard "$one"
mkdir -p inputs/check-tla
changed_input=$(commit changed inputs/check-tla/model.tla)
reset_indexes "$one"
packages 15
{ checks; run 15 "$changed_input" check-packages completed success; } | jq -s . > "$work/runs"
expect "a changed input needs a new check, not the old green run" \
  'all(.[]; .run == "" and (.waiting | contains("check-tla (no check for changed inputs)")))'
{ checks; run 15 "$changed_input" check-packages completed success; run 16 "$changed_input" check-tla completed success; } | jq -s . > "$work/runs"
expect "a check at the changed-input commit makes it eligible" 'all(.[]; .run == "15")'
git reset -q --hard "$one"
echo changed_action > code
changed_action=$(commit changed .github/actions/inner/script.sh)
reset_indexes "$one"
packages 17
{ checks; run 17 "$changed_action" check-packages completed success; } | jq -s . > "$work/runs"
expect "changed transitive local action invalidates inherited evidence" \
  'all(.[]; .run == "" and (.waiting | contains("check-changes (no check for changed inputs)")))'
{ checks; run 17 "$changed_action" check-packages completed success; run 18 "$changed_action" check-changes completed success; } | jq -s . > "$work/runs"
expect "exact-head reusable workflow check makes it eligible" 'all(.[]; .run == "17")'
git reset -q --hard "$one"
echo changed_reusable > code
changed_reusable=$(commit changed .github/workflows/reusable.yml)
{ checks; run 17 "$changed_reusable" check-packages completed success; } | jq -s . > "$work/runs"
expect "changed local reusable workflow invalidates inherited evidence" \
  'all(.[]; .run == "" and (.waiting | contains("check-changes (no check for changed inputs)")))'
git reset -q --hard "$one"
echo changed_unrelated > code
changed_unrelated=$(commit unrelated .github/actions/unrelated/action.yml)
{ checks; run 17 "$changed_unrelated" check-packages completed success; } | jq -s . > "$work/runs"
expect "unreferenced local action does not invalidate older evidence" 'all(.[]; .run == "17")'
git reset -q --hard "$three"
reset_indexes "$released"
checks | jq -s . > "$work/runs"
expect "all pass with one tested run" 'all(.[]; .run == "1" and .receipt == "1")'
# A later failure is not evidence against an earlier eligible commit with its own valid checks.
packages 8
{ checks; run 8 "$three" check-packages completed success; run 21 "$three" check-tla completed failure; } | jq -s . > "$work/runs"
job "Model check" failure > "$work/jobs-21"
expect "an unrelated later check failure does not erase older evidence" 'all(.[]; .run == "1")'
checks | jq -s . > "$work/runs"
printf '%s 2026.1.2 2026.1.2\n' "$one" > "$work/index-arch-repo"
expect "a late system catches up and Arch stays put" '.[0].run == "" and .[1].run == "1" and .[2].run == "1"'
reset_indexes "$one"
expect "nothing ships twice" 'all(.[]; .run == "")'

packages 7 debian install
packages 8
{ checks; run 7 "$two" check-packages completed failure; run 8 "$three" check-packages completed success; } | jq -s . > "$work/runs"
expect "newest qualifying run supersedes a skipped version" --arg sha "$three" 'all(.[]; .run == "8" and .sha == $sha and .failed == "")'
reset_indexes "$three"
expect "a stale run cannot go back" 'all(.[]; .run == "")'

printf '%s 2026.1.4 2026.1.4\nrecover\n' "$three" > "$work/index-apt-debian"
expect "a verified recovery can finish the same version" '.[2].run == "8" and .[0].run == "" and .[1].run == ""'

reset_indexes "$released"
packages 7
packages 8
{ checks; run 7 "$two" check-packages completed success; run 8 "$three" check-packages completed success; } | jq -s . > "$work/runs"
printf '\n# changed\n' >> .github/workflows/check-arch.yml
git add .github/workflows/check-arch.yml
git commit -qm 'changed check-arch workflow'
workflow=$(git rev-parse HEAD)
PUBLISH=true expect "a commit with older workflow files waits, since GitHub refuses its tag" \
  'all(.[]; .run == "" and .failed == "" and (.waiting | contains("other workflow files")))'
git tag v2026.1.3 "$three"
PUBLISH=true expect "a commit that has its tag still ships" 'all(.[]; .run == "8")'
git tag -d v2026.1.3 > /dev/null
packages 13
{ checks; run 8 "$three" check-packages completed success; run 13 "$workflow" check-packages completed success; run 14 "$workflow" check-arch completed success; } | jq -s . > "$work/runs"
PUBLISH=true expect "the first tested commit with the new workflow files ships" 'all(.[]; .run == "13")'
git reset -q --hard "$three"
cat > tools/rerun-unacquired.sh <<'RERUN'
#!/usr/bin/env bash
echo "$*" >> "$FIXTURE/reruns"
[[ -f $FIXTURE/rerunnable ]] && ! grep -Fxq "$1" "$FIXTURE/rerunnable" || echo rerun
RERUN
chmod +x tools/rerun-unacquired.sh
packages 7
packages 8 debian install
job "Model check" cancelled > "$work/jobs-9"
cp "$work/jobs-9" "$work/jobs-10"
{
  checks; run 7 "$two" check-packages completed success; run 8 "$three" check-packages completed failure
  run 9 "$two" check-tla completed cancelled; run 10 "$three" check-tla completed cancelled
} | jq -s . > "$work/runs"
PUBLISH=true expect "a check that a newer push took out of the queue runs again for each system's newest tested packages" '
  all(.[]; .run == "1" and (.waiting | contains("check-tla (requeued)"))) and all(.[:2][]; .failed == "")'
[[ $(sort "$work/reruns") == $'10 --superseded\n9 --superseded' ]] || { echo "FAIL re-runs asked: $(cat "$work/reruns")"; exit 1; }

packages 8
job "Model check" failure > "$work/jobs-11"
job "Desktop" cancelled > "$work/jobs-12"
echo 9 > "$work/rerunnable"
retried() { # <what> <expected re-runs> <newest commit's checks...>
  local what=$1 asked=$2
  shift 2
  { checks; run 7 "$two" check-packages completed success; run 8 "$three" check-packages completed success
    run 9 "$two" check-tla completed cancelled; "$@"; } | jq -s . > "$work/runs"
  rm -f "$work/reruns"
  PUBLISH=true expect "$what" --arg two "${two:0:10}" 'all(.[]; .waiting | contains($two + " check-tla (requeued)"))'
  [[ $(sort "$work/reruns") == "$asked" ]] || { echo "FAIL re-runs asked: $(cat "$work/reruns")"; exit 1; }
}
failed_newest() { run 11 "$three" check-tla completed failure; run 12 "$three" check-changes completed cancelled; }
started_newest() { run 10 "$three" check-tla completed cancelled; }
retried "a real failure on the newest commit leaves the retry to an older one" $'11\n9 --superseded' failed_newest
retried "a cancelled check that had started leaves the retry to an older commit" $'10 --superseded\n9 --superseded' started_newest

tooling=$(commit tooling tools/repo-stable.sh)
if tools/release-ready.sh --changed "$three" "$tooling"; then exit 1; fi
product=$(commit product code)
tools/release-ready.sh --changed "$three" "$product"
echo 'pass release tooling alone does not plan package builds'
