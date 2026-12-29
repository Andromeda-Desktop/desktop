#!/usr/bin/env bash
# What a release tag <app>-vYYYY.M.N builds: app, version, units and whether Linux packages can ship, for GITHUB_OUTPUT.
# Both callers run it: release.yml's plan and release-apps.yml. PUBLISH=true also tags libdesk's module apps.
set -euo pipefail
app=${TAG%%-v*} version=${TAG#*-v}
[[ $version =~ ^[0-9]{4}\.[0-9]{1,2}\.[0-9]+$ ]] || { echo "::error::$TAG is not <app>-vYYYY.M.N"; exit 1; }
# The module apps link libdesk shared: one app alone needs the libdesk that each repository serves to have this ABI.
linux=true
case $app in
  files|terminal|player|viewer|calculator|editor|time|store|notes|markup|wallpaper)
    units=$app
    if ! why=$(tools/app-release-gate.sh HEAD); then
      fix="push libdesk-v$(tools/unit-version.sh libdesk next)"
      [[ $app == terminal || $app == player ]] || { echo "::error::$why: $fix"; exit 1; }
      echo "::warning::$why: this release ships the macOS app only; for Linux, $fix"
      linux=false
    fi
    ;;
  libdesk) units="libdesk files terminal player viewer calculator editor time store notes markup wallpaper" ;;
  *) units=$app ;;
esac
# The module apps' release pages carry their own tags at the same commit; a workflow token's tag starts no run.
if [[ $app == libdesk && ${PUBLISH:-false} == true ]]; then
  for unit in files terminal player viewer calculator editor time store notes markup wallpaper; do
    tag=$unit-v$version
    if ! git rev-parse -q --verify "refs/tags/$tag" > /dev/null; then
      git tag "$tag" HEAD
      git push origin "refs/tags/$tag"
    fi
    [[ $(git rev-parse "$tag^{commit}") == $(git rev-parse HEAD) ]] || { echo "::error::$tag is not at $TAG"; exit 1; }
  done
fi
printf 'app=%s\nversion=%s\nunits=%s\nlinux=%s\n' "$app" "$version" "$units" "$linux" >> "${GITHUB_OUTPUT:-/dev/stdout}"
