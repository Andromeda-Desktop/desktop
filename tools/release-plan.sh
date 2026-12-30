#!/usr/bin/env bash
# The versions of the next release, for a commit whose packages are built before anybody knows whether they ship.
#   tools/release-plan.sh plan      in check-packages.yml: writes go, libdesk and core to GITHUB_OUTPUT and to
#                                   release-plan.env, which travels with the packages. go=false: nothing shipped changed.
#   tools/release-plan.sh taken     prints the planned tags that exist by now (LIBDESK and CORE); empty: the packages
#                                   can ship under their versions
set -euo pipefail
cd "$(dirname "$0")/.."
case $1 in
  plan)
    # A release that is publishing takes its versions with its tags: count after it.
    for ((i = 0; i < 40; i++)); do
      busy=$(gh run list --workflow release.yml --limit 20 --json status --jq '[.[] | select(.status == "in_progress")] | length')
      [[ $busy != 0 ]] || break
      sleep 30
    done
    git fetch --quiet --tags origin
    last=$(git describe --tags --abbrev=0 --match 'v[0-9]*' HEAD)
    if [[ ${GITHUB_EVENT_NAME:-} == push ]] && ! tools/release-ready.sh --changed "$last" HEAD; then
      echo "go=false" >> "$GITHUB_OUTPUT"
      echo "Nothing shipped changed since $last: no packages." >> "$GITHUB_STEP_SUMMARY"
      exit 0
    fi
    libdesk=$(tools/unit-version.sh libdesk next) core=$(tools/unit-version.sh core next)
    printf 'libdesk=%s\ncore=%s\n' "$libdesk" "$core" > release-plan.env
    cat release-plan.env >> "$GITHUB_OUTPUT"
    echo "go=true" >> "$GITHUB_OUTPUT"
    echo "packages of $(git rev-parse --short HEAD): libdesk-v$libdesk, v$core" >> "$GITHUB_STEP_SUMMARY"
    ;;
  taken)
    git fetch --quiet --tags origin
    for tag in "libdesk-v$LIBDESK" "v$CORE"; do
      ! git rev-parse -q --verify "refs/tags/$tag" > /dev/null || echo "$tag"
    done
    ;;
  *) exit 2 ;;
esac
