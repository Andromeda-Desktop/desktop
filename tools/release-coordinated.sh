#!/usr/bin/env bash
set -euo pipefail
system=$1 sha=$2 run=$3 receipt=$4
repo=${GITHUB_REPOSITORY:?}
here=$(cd "$(dirname "$0")" && pwd)
kind=apt release=repo base=26.04 extension=deb
case $system in
  arch) kind=arch base=arch extension=pkg.tar.zst ;;
  debian) release=debian base=testing ;;
  ubuntu) ;;
  *) exit 2 ;;
esac

work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
gh run download "$run" -n "tested-$receipt" -D "$work"
tested=$work/tested.json
plan_name=$(jq -er '.plan | select(test("^release-plan-[0-9]+$"))' "$tested")
gh run download "$run" -n "$plan_name" -D "$work"
plan=$work/release-plan.env
planned_sha=$(sed -n 's/^sha=//p' "$plan")
core=$(sed -n 's/^core=//p' "$plan")
libdesk=$(sed -n 's/^libdesk=//p' "$plan")
version='^[0-9]{4}\.[0-9]{1,2}\.[0-9]+$'
[[ $sha == "$planned_sha" && $core =~ $version && $libdesk =~ $version ]] ||
  { echo "::error::$system: invalid release-plan from run $run" >&2; exit 1; }
echo "$system: ${sha:0:10}, v$core and libdesk-v$libdesk, package run $run, install check $receipt"

apps=$(jq -er '.apps' "$tested")
packages=$(jq -er '.core' "$tested")
app_symbols=$(jq -er '.app_symbols' "$tested")
core_symbols=$(jq -er '.core_symbols' "$tested")
if [[ $system == arch ]]; then
  [[ $apps =~ ^arch-[0-9]+$ && $packages =~ ^core-[0-9]+$ && $app_symbols == symbols-apps-"$apps" && -z $core_symbols ]]
else
  [[ $apps == deb-"$base"-* && ${apps##*-} =~ ^[0-9]+$ && $packages == apt-"$base"-* && ${packages##*-} =~ ^[0-9]+$ &&
    $app_symbols == symbols-apps-${apps#deb-} && $core_symbols == symbols-core-${packages#apt-} ]]
fi
args=(-n "$apps" -n "$packages" -n "$app_symbols")
[[ -z $core_symbols ]] || args+=(-n "$core_symbols")
gh run download "$run" "${args[@]}" -D "$work/artifacts"
artifacts=$work/artifacts
"$here/collect-artifacts.sh" "$work/new" "$artifacts/$apps"/*."$extension" "$artifacts/$packages"/*."$extension"

export RELEASE_COMMIT=$sha RELEASE_CORE=$core RELEASE_LIBDESK=$libdesk RELEASE_GATE_RESULT=$work/gate
if jq -e 'has("packages")' "$tested" > /dev/null; then
  jq -e '.packages' "$tested" > "$work/tested-files.json"
  "$here/repo-check.py" "$kind" "$work/new" --verify-files "$work/tested-files.json"
  export RELEASE_FILES=$work/tested-files.json RELEASE_RUN=$run RELEASE_INSTALL=$receipt
fi
PUBLISH=false "$here/repo-publish.sh" "$kind" "$release" "$work/new"
[[ ${PUBLISH:-true} == true ]] || exit 0

export KEEP_RELEASE_ASSETS=true
# Stable takes the tested set from its core release, so it stays there after Early moves on.
set_files=()
if [[ -n ${RELEASE_FILES:-} ]]; then
  mkdir "$work/set"
  for file in "$work/new"/*."$extension"; do
    name=${file##*/}
    cp "$file" "$work/set/set-$system-${name//:/.}"
  done
  set_files=("$work/set/"*)
fi
if [[ -f $work/gate ]]; then
  if [[ $(cat "$work/gate") == published ]]; then
    "$here/repo-publish.sh" "$kind" "$release" "$work/new"
    # A newer commit can have taken Early meanwhile; then nothing says that it served this set.
    if [[ $(cat "$work/gate") == published && -n ${RELEASE_FILES:-} ]]; then
      "$here/release-publish.sh" "v$core" - "$core" "${set_files[@]}"
      "$here/repo-publish.sh" "$kind" "$release" --record
    fi
  fi
  exit 0
fi

# shellcheck source=tools/publish-lock.sh
source "$here/publish-lock.sh"
unit_list=$(TAG=libdesk-v$libdesk PUBLISH=false GITHUB_OUTPUT=/dev/stdout "$here/app-release-version.sh")
read -ra units < <(sed -n 's/^units=//p' <<< "$unit_list")
tags=("v$core")
for unit in "${units[@]}"; do tags+=("$unit-v$libdesk"); done

(
  trap publish_unlock EXIT
  publish_lock release-tags
  git fetch --quiet --tags origin
  reserved=$(git tag --points-at "$sha" --list 'v[0-9]*' 'libdesk-v[0-9]*')
  for tag in $reserved; do
    if [[ $tag != "v$core" && $tag != "libdesk-v$libdesk" ]]; then
      echo "::error::$system: $sha already has $tag but run $run planned v$core and libdesk-v$libdesk" >&2
      exit 1
    fi
  done
  for tag in "${tags[@]}"; do
    if existing=$(git rev-parse -q --verify "refs/tags/$tag^{commit}") && [[ $existing != "$sha" ]]; then
      echo "::error::$system: $tag points to $existing but run $run planned $sha" >&2
      latest=$(git tag --list 'v[0-9]*' --sort=-version:refname | sed -n '1p')
      if [[ -z $reserved ]] && git merge-base --is-ancestor "$latest" "$sha" &&
        [[ $(gh run view "$run" --json status --jq .status) == completed ]]; then
        gh run rerun "$run"
      fi
      exit 1
    fi
  done
  missing=()
  for tag in "${tags[@]}"; do
    git rev-parse -q --verify "refs/tags/$tag" > /dev/null || missing+=("$tag")
  done
  if ((${#missing[@]})); then
    # All or none: a refused push leaves no half-tagged version.
    git push --atomic origin "${missing[@]/#/$sha:refs/tags/}"
    for tag in "${missing[@]}"; do git tag "$tag" "$sha"; done
  fi
  "$here/release-publish.sh" "v$core" - "$core"
  for unit in "${units[@]}"; do "$here/release-publish.sh" "$unit-v$libdesk" "$unit" "$libdesk"; done

  # A dispatch is also discoverable by name if the request succeeded before its receipt was saved.
  tag="libdesk-v$libdesk"
  if gh release download "$tag" -R "$repo" -p mac-dispatch.json -D "$work" 2> /dev/null; then
    jq -e '.workflow_run_id | type == "number"' "$work/mac-dispatch.json" > /dev/null
  else
    title="release-mac $libdesk $sha"
    mac_run() {
      gh api --paginate --slurp "repos/$repo/actions/workflows/release-mac.yml/runs?event=workflow_dispatch&per_page=100" |
        jq -c --arg title "$title" '[.[].workflow_runs[] | select(.display_title == $title)] | first | if . then {workflow_run_id: .id} else empty end'
    }
    dispatch=$(mac_run)
    if [[ -z $dispatch ]]; then
      gh api "repos/$repo/actions/workflows/release-mac.yml/dispatches" \
        -f ref=main -f "inputs[version]=$libdesk" -f "inputs[ref]=$sha" > /dev/null
      # GitHub lists a new run some seconds after the request.
      for _ in $(seq 24); do
        dispatch=$(mac_run)
        [[ -z $dispatch ]] || break
        sleep 5
      done
    fi
    if [[ -n $dispatch ]]; then
      echo "$dispatch" > "$work/mac-dispatch.json"
      gh release upload "$tag" -R "$repo" "$work/mac-dispatch.json"
    else
      echo "::warning::$system: release-mac.yml was started for $libdesk but its run is not listed yet"
    fi
  fi

  if [[ $system == debian ]] && ! gh release view debian -R "$repo" > /dev/null 2>&1; then
    gh release create debian -R "$repo" --latest=false --title "Debian apt repository" \
      --notes "Rolling apt repository for Debian testing, sid and Kali. See README.md."
  fi

  for file in install.sh andromeda-release.asc; do git show "$sha:$file" > "$work/$file"; done
  "$here/release-publish.sh" "v$core" - "$core" "$work/install.sh" "$work/andromeda-release.asc"
  if [[ $(git tag --list 'v[0-9]*' --sort=-version:refname | sed -n '1p') == "v$core" ]]; then
    for file in install.sh andromeda-release.asc; do
      if ! gh release download repo -R "$repo" -p "$file" -O "$work/current-$file" 2> /dev/null ||
        ! cmp -s "$work/current-$file" "$work/$file"; then
        gh release upload repo -R "$repo" --clobber "$work/$file"
      fi
    done
  fi
)

shopt -s nullglob
tag_assets=()
case $system in
  arch)
    for unit in "${units[@]}"; do
      names=$(python3 "$here/app_definition.py" tag-packages arch "$unit")
      unit_assets=()
      for name in $names; do unit_assets+=("$artifacts/$apps"/"$name"-*.pkg.tar.zst); done
      "$here/release-publish.sh" "$unit-v$libdesk" "$unit" "$libdesk" "${unit_assets[@]}"
    done
    tag_assets+=("$artifacts/$packages"/*)
    ;;
  ubuntu) tag_assets+=("$artifacts/$packages"/* "$artifacts/$core_symbols"/*) ;;
  debian) tag_assets+=("$artifacts/$core_symbols"/*) ;;
esac
"$here/release-publish.sh" "libdesk-v$libdesk" libdesk "$libdesk" "$artifacts/$app_symbols"/*
"$here/release-publish.sh" "v$core" - "$core" "${tag_assets[@]}" "${set_files[@]}"
"$here/repo-publish.sh" "$kind" "$release" "$work/new"
if [[ -n ${RELEASE_FILES:-} && ! ( -f $work/gate && $(cat "$work/gate") == superseded ) ]]; then
  "$here/repo-publish.sh" "$kind" "$release" --record
fi
