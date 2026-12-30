#!/usr/bin/env bash
# Installs every deb of DIR together in a clean container: their dependencies on each other and on the distro resolve.
#   tools/debs-install.sh 26.04|testing DIR
# Left out: the metapackage andromeda, which needs Link, and debug symbols.
set -euo pipefail
base=$1 dir=$(realpath "$2")
[[ $base == [0-9]* ]] && image=ubuntu:$base || image=debian:$base
[[ -z ${CI:-} ]] || image=ghcr.io/andromeda-desktop/desktop-ci/$image
docker run --rm --network host -v "$dir:/debs:ro" -e DEBIAN_FRONTEND=noninteractive "$image" bash -c '
  set -euo pipefail
  apt-get -o Acquire::Retries=5 update -qq
  mapfile -t debs < <(ls /debs/*.deb | grep -v "/andromeda_\|/andromeda-link\|-dbgsym_")
  apt-get install -y -qq "${debs[@]}"
  echo "PASS: ${#debs[@]} debs installed together"'
