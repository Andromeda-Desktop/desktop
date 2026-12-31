#!/usr/bin/env bash
# Rebuilds keep this run's versions once any of its tags exists.
set -euo pipefail
cd "$(dirname "$0")/.."

git fetch --quiet --tags origin
sha=$(git rev-parse HEAD)
last=$(git describe --tags --abbrev=0 --match 'v[0-9]*' HEAD)
reserved_core=$(git tag --points-at "$sha" --list 'v[0-9]*' --sort=-version:refname | sed -n '1p')
reserved_libdesk=$(git tag --points-at "$sha" --list 'libdesk-v[0-9]*' --sort=-version:refname | sed -n '1p')
artifact=$(gh api --paginate --slurp "repos/$GITHUB_REPOSITORY/actions/runs/$GITHUB_RUN_ID/artifacts?per_page=100" |
  jq -r '[.[].artifacts[] | select(.name | test("^release-plan-[0-9]+$"))] | max_by(.id) | .name // empty')
replan=false
if [[ -n $artifact ]]; then
  gh run download "$GITHUB_RUN_ID" -n "$artifact"
  prior_core=$(sed -n 's/^core=//p' release-plan.env)
  prior_libdesk=$(sed -n 's/^libdesk=//p' release-plan.env)
  unit_list=$(TAG=libdesk-v$prior_libdesk PUBLISH=false GITHUB_OUTPUT=/dev/stdout tools/app-release-version.sh)
  read -ra units < <(sed -n 's/^units=//p' <<< "$unit_list")
  planned=("v$prior_core")
  for unit in "${units[@]}"; do planned+=("$unit-v$prior_libdesk"); done
  if [[ -z $reserved_core && -z $reserved_libdesk ]] &&
    [[ -n $(git tag --list "${planned[@]}") ]]; then
    replan=true
  fi
elif [[ ${GITHUB_EVENT_NAME:-} == push && -z $reserved_core && -z $reserved_libdesk ]] &&
  ! tools/release-ready.sh --changed "$last" HEAD; then
  echo "go=false" >> "$GITHUB_OUTPUT"
  echo "Nothing shipped changed since $last: no packages." >> "$GITHUB_STEP_SUMMARY"
  exit 0
fi

if [[ -z $artifact || $replan == true ]]; then
  artifact=release-plan-$GITHUB_RUN_ATTEMPT
  libdesk=${reserved_libdesk#libdesk-v}
  core=${reserved_core#v}
  [[ -n $libdesk ]] || libdesk=$(tools/unit-version.sh libdesk next)
  [[ -n $core ]] || core=$(tools/unit-version.sh core next)
  printf 'sha=%s\nlibdesk=%s\ncore=%s\n' "$sha" "$libdesk" "$core" > release-plan.env
  echo "fresh=true" >> "$GITHUB_OUTPUT"
fi
cat release-plan.env >> "$GITHUB_OUTPUT"
printf '%s\n' "artifact=$artifact" go=true >> "$GITHUB_OUTPUT"
cat release-plan.env >> "$GITHUB_STEP_SUMMARY"
