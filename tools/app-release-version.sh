#!/usr/bin/env bash
# What a release tag <app>-vYYYY.M.N builds: app, version, units and whether Linux packages can ship, for GITHUB_OUTPUT.
# Both callers run it: release.yml's plan and release-apps.yml. PUBLISH=true also tags libdesk's module apps.
set -euo pipefail
registry=${ANDROMEDA_REGISTRY_READER:-tools/app_definition.py}
app=${TAG%%-v*} version=${TAG#*-v}
[[ $version =~ ^[0-9]{4}\.[0-9]{1,2}\.[0-9]+$ ]] || { echo "::error::$TAG is not <app>-vYYYY.M.N"; exit 1; }
# The module apps link libdesk shared: one app alone needs the libdesk that each repository serves to have this ABI.
linux=true
macos=
group=$(python3 "$registry" group "$app")
[[ $group == libdesk ]] || { echo "::error::$app is not an app release unit"; exit 1; }
if [[ $app == libdesk ]]; then
  units=$(python3 "$registry" tag-units libdesk)
  macos=$(python3 "$registry" apps macos-arm64)
else
  members=$(python3 "$registry" tag-units libdesk)
  [[ " $members " == *" $app "* ]] || { echo "::error::$app does not have an app release tag"; exit 1; }
  units=$app
  platforms=$(python3 "$registry" platforms "$app")
  [[ " $platforms " != *" macos-arm64 "* ]] || macos=$app
  [[ " $platforms " == *" linux "* ]] || linux=false
  abi=$(python3 "$registry" abi "$app")
  if [[ $linux == true && -n $abi ]] && ! why=$(tools/app-release-gate.sh HEAD); then
    fix="push libdesk-v$(tools/unit-version.sh libdesk next)"
    [[ -n $macos ]] || { echo "::error::$why: $fix"; exit 1; }
    echo "::warning::$why: this release ships the macOS app only; for Linux, $fix"
    linux=false
  fi
fi
# The module apps' release pages carry their own tags at the same commit; a workflow token's tag starts no run.
if [[ $app == libdesk && ${PUBLISH:-false} == true ]]; then
  for unit in ${units#libdesk}; do
    tag=$unit-v$version
    if ! git rev-parse -q --verify "refs/tags/$tag" > /dev/null; then
      git tag "$tag" HEAD
      git push origin "refs/tags/$tag"
    fi
    [[ $(git rev-parse "$tag^{commit}") == $(git rev-parse HEAD) ]] || { echo "::error::$tag is not at $TAG"; exit 1; }
  done
fi
printf 'app=%s\nversion=%s\nunits=%s\nlinux=%s\nmacos=%s\n' "$app" "$version" "$units" "$linux" "${macos# }" >> "${GITHUB_OUTPUT:-/dev/stdout}"
