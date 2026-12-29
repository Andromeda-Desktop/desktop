#!/usr/bin/env bash
# Usage: tools/ci-cache.sh pull|push <name> <dir>
# A build cache directory as a one-layer image in CI_REGISTRY (tools/ubuntu-image.sh says why). Only test builds use it:
# every branch writes it, so a release never may. A failure means no cache was kept; the caller goes on without.
set -euo pipefail
source "$(dirname "$0")/ubuntu-image.sh"
ref=${CI_REGISTRY:?}/build-cache-$2:latest
case $1 in
  pull)
    mkdir -p "$3"
    docker pull -q "$ref"
    id=$(docker create "$ref" none)
    docker cp -q "$id:/cache/." "$3/"
    docker rm "$id" > /dev/null
    docker rmi "$ref" > /dev/null
    ;;
  push)
    # Cargo unpacks its sources again. Crates of old lock files pile up in target: past 4 GB it starts anew.
    skip=(--exclude=./cargo/registry/src)
    for target in target link-target; do
      [[ ! -d $3/$target || $(du -sm "$3/$target" | cut -f 1) -lt 4000 ]] || skip+=("--exclude=./$target")
    done
    tar -C "$3" "${skip[@]}" --transform 's|^\.|cache|S' -c . | docker import - "$ref" > /dev/null
    docker push -q "$ref"
    prune_registry "build-cache-$2" 4
    ;;
  *) exit 2 ;;
esac
du -sh "$3"/*
