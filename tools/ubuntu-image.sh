# Sourced by tools/ubuntu-build.sh and tools/ubuntu-e2e.sh.
# With CI_REGISTRY set (e2e.yml, check-ubuntu.yml, logged in to it), images and the build cache live there: GitHub's own
# cache lets a branch read only main's entries and its own, inside the 10 GiB that the release caches need. The registry
# has neither limit, so a run on any branch starts from what the last runs built.

# make_image <name> <ubuntu-version>: the Dockerfile on stdin as the local image <name>:ubuntu-<version>. The registry's
# copy is keyed by the Dockerfile, the layers of <base-image> (third argument) and the week, so packages stay current.
make_image() {
  local name=$1 version=$2 base=${3:-} text ref=
  text=$(cat)
  if [[ -n ${CI_REGISTRY:-} ]]; then
    ref=$CI_REGISTRY/$name:$version-$(date -u +%G.%V)-$({
      printf '%s\n' "$text"
      [[ -z $base ]] || docker image inspect -f '{{json .RootFS.Layers}}' "$base"
    } | sha256sum | cut -c 1-16)
    if docker pull -q "$ref"; then
      docker tag "$ref" "$name:ubuntu-$version"
      return 0
    fi
  fi
  docker build --progress=plain --provenance=false -t "$name:ubuntu-$version" - <<< "$text"
  [[ -n $ref ]] || return 0
  # A failed push costs the next run its time, not this run its result.
  docker tag "$name:ubuntu-$version" "$ref"
  docker push -q "$ref" && prune_registry "$name" 12 || echo "not kept in the registry: $ref"
}

# prune_registry <name> <n>: keep the newest n versions of a package that only these scripts write.
prune_registry() {
  local path=${CI_REGISTRY#ghcr.io/}
  local package="orgs/${path%%/*}/packages/container/$(printf '%s/%s' "${path#*/}" "$1" | sed 's|/|%2F|g')"
  gh api "$package/versions?per_page=100" --jq ".[$2:][].id" | while read -r id; do
    gh api -X DELETE "$package/versions/$id" || true
  done || true
}

# The zig build of libghostty-vt takes minutes. take_libghostty <source tree> <dir> puts the build kept in <dir> into the
# tree; tools/build-libghostty.sh reuses it while its stamp (version, features, patches) matches. keep_libghostty, with the
# same arguments, keeps the tree's build there. Test builds only: a release builds its own.
take_libghostty() {
  [[ ! -f $2/libghostty-vt/.version ]] || cp -a "$2/libghostty-vt" "$1/andromeda-term/"
}
keep_libghostty() {
  [[ -f $1/andromeda-term/libghostty-vt/.version ]] || return 0
  rm -rf "$2/libghostty-vt" && cp -a "$1/andromeda-term/libghostty-vt" "$2/"
}

# ccache_misses <image> <ccache dir>: the files that the last build compiled itself; the hits go to the log.
ccache_misses() {
  docker run --rm --user "$(id -u):$(id -g)" -v "$2:/ccache" -e CCACHE_DIR=/ccache "$1" ccache --print-stats |
    awk '$1 == "direct_cache_hit" || $1 == "preprocessed_cache_hit" { hits += $2 } $1 == "cache_miss" { misses = $2 }
      END { print misses + 0; print "ccache: " hits + 0 " hits, " misses + 0 " misses" > "/dev/stderr" }' || echo 0
}
