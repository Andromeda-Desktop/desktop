#!/usr/bin/env bash
# Creates the release of an existing tag and uploads FILES. NOTES_UNIT heads the notes with tools/release-notes.sh; "-" keeps GitHub's
# generated notes only. Never marked Latest: the rolling `repo` release stays Latest.
#   tools/release-publish.sh TAG NOTES_UNIT VERSION [FILE...]
# Env: GH_TOKEN, GITHUB_REPOSITORY.
set -euo pipefail
tag=$1 unit=$2 version=$3
shift 3
repo=${GITHUB_REPOSITORY:?}
keep=${KEEP_RELEASE_ASSETS:-false}
if [[ $keep != true ]] || ! gh release view "$tag" -R "$repo" > /dev/null 2>&1; then
  notes=()
  [[ $unit == - ]] || notes=(--notes "$("$(dirname "$0")/release-notes.sh" "$unit" "$version")")
  gh release create "$tag" -R "$repo" --verify-tag --latest=false --generate-notes "${notes[@]}" \
    || gh release view "$tag" -R "$repo" > /dev/null
fi
if [[ $keep == true ]]; then
  # shellcheck source=tools/release-assets.sh
  source "$(dirname "$0")/release-assets.sh"
  release_assets "$tag" "$@"
elif (($#)); then
  gh release upload "$tag" -R "$repo" --clobber "$@"
fi
