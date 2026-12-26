#!/usr/bin/env bash
# Prints the libdesk ABI: a hash of every header libdesk's headers can include (src and protocols, through their
# symlinks into motion/ and protocol/), the Wayland protocol XML and the design tokens. Apps link libdesk shared and
# include its internal headers, so any such change is a new ABI. The libdesk package provides it and each app depends on it.
#   tools/libdesk-abi.sh [DIR]    hash the tree in DIR (default: this checkout)
#   tools/libdesk-abi.sh --rev REV  hash the files of commit REV
set -euo pipefail
export LC_ALL=C
# The kit's folders; a commit of a published release can hold the libdesk-* names.
kit='^(libdesk-.*|andromeda-(ui|app-kit|services|term))$'
if [[ ${1:-} == --rev ]]; then
  # A commit's tree, extracted: some headers are symlinks, and find hashes the file they point to.
  repo=$(dirname "$0")/.. rev=$2
  tree=$(mktemp -d)
  trap 'rm -rf "$tree"' EXIT
  mapfile -t folders < <(git -C "$repo" ls-tree --name-only "$rev" | grep -E "$kit")
  git -C "$repo" archive "$rev" -- "${folders[@]}" protocol motion | tar -x -C "$tree"
  set -- "$tree"
fi
cd "${1:-$(dirname "$0")/..}"
mapfile -t roots < <(for folder in *; do
  [[ $folder =~ $kit ]] || continue
  for part in src protocols; do [[ ! -d $folder/$part ]] || echo "$folder/$part"; done
done)
[[ ${#roots[@]} -gt 0 ]]
abi=$({ find -L "${roots[@]}" \( -name '*.h' -o -name '*.xml' \) -print0 | sort -z |
  xargs -0 sha256sum; sha256sum protocol/design-tokens.toml; } | sha256sum | cut -c1-16)
[[ -n $abi ]]
echo "$abi"
