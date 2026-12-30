#!/usr/bin/env bash
# Merges packages into a shared repository release and uploads it: the pacman repository or the apt repository of
# one base. The index keeps every other unit's entries: pacman the highest version of each package, apt the newest
# $apt_versions. Package files no index lists any more leave the release. After the upload it reads the index back;
# when another run replaced it in the meantime (its packages are missing), it merges again.
# The published index is merged only under the release key's signature: signing it again would vouch for whatever anyone
# with write access to the release put there. An upload that was cut off leaves an index and a signature that do not fit;
# index-arch.gpg or index-apt.gpg holds the index and its signature in one asset for that.
#   tools/repo-publish.sh arch RELEASE DIR [--exact]    DIR holds *.pkg.tar.zst
#   tools/repo-publish.sh apt RELEASE DIR [--exact]     DIR holds *.deb
# Env: GH_TOKEN, GITHUB_REPOSITORY, RELEASE_GPG_KEY; PUBLISH=false builds the index in ./repo-out only.
set -euo pipefail
kind=$1 release=$2 src=$(realpath "$3")
mode=${4:---merge}
case $mode in --merge | --exact) ;; *) exit 2 ;; esac
repo=${GITHUB_REPOSITORY:?}
out=$PWD/repo-out
here=$(dirname "$(realpath "$0")")
apt_versions=3

# shellcheck source=tools/repo-index.sh
source "$here/repo-index.sh"
echo "$RELEASE_GPG_KEY" | gpg --batch --import 2> /dev/null
key=$(gpg --list-secret-keys --with-colons | awk -F: '/^fpr/{print $10; exit}')

published() {
  if [[ $mode == --merge && $kind == apt && -f $1/Packages ]] && ! grep -q '[^[:space:]]' "$1/Packages"; then
    return 0
  fi
  signed_index "$1"
}

# Puts the published index files into $1, or ends the run. The dry runs hold no lock, so they can meet an upload.
fetch_index() {
  local dir=$1 try patterns=()
  for try in 1 2 3 4; do
    rm -rf "$dir" && mkdir -p "$dir"
    download_index "$dir" 2> /dev/null || true
    if published "$dir"; then return 0; fi
    ((try == 4)) || sleep 20
  done
  rm -rf "$dir" && mkdir -p "$dir"
  if gh release download "$release" -R "$repo" -D "$dir" -p "index-$kind.gpg" 2> /dev/null \
    && signed --output "$dir/index.tar" --decrypt "$dir/index-$kind.gpg" \
    && read -ra patterns < <(index_files) && tar -xf "$dir/index.tar" -C "$dir" --no-same-owner "${patterns[@]}"; then
    echo "::warning::repo-publish: the published $kind index of $release does not fit its signature; using the last whole one" >&2
    return 0
  fi
  echo "::error::repo-publish: the published $kind index of $release is not signed by the release key; nothing is merged" >&2
  exit 1
}

exact_base() {
  local response id assets pattern
  rm -rf "$out.base"
  mkdir -p "$out.base"
  if response=$(gh api --include "repos/$repo/releases/tags/$release"); then
    id=$(sed '1,/^\r\?$/d' <<< "$response" | jq -er .id)
    assets=$(gh api --paginate "repos/$repo/releases/$id/assets?per_page=100" -q '.[].name')
    if [[ $kind == arch ]]; then pattern='^(andromeda\.(db|files)(\.tar\.gz)?(\.sig)?|index-arch\.gpg)$'
    else pattern='^(Packages(\.gz)?|InRelease|Release(\.gpg)?|index-apt\.gpg)$'; fi
    if grep -qE "$pattern" <<< "$assets"; then fetch_index "$out.base"; fi
  elif [[ ! ${response%%$'\n'*} =~ ^HTTP/[^[:space:]]+[[:space:]]404([[:space:]]|$) ]]; then
    return 1
  fi
}

# The new index files under one signature, in one asset.
pack_index() {
  local files
  read -ra files < <(index_files)
  tar -cf - -C "$out" "${files[@]}" | gpg --batch --yes --sign -u "$key" -o "$out.whole/index-$kind.gpg"
}

merge_arch() {
  if [[ $mode == --merge ]]; then
    for file in $(index_files); do cp "$out.base/$file" "$out/"; done
  fi
  # GitHub rewrites ':' in asset names (the epoch); pacman reads the version from inside the package.
  for package in "$src"/*.pkg.tar.zst; do
    name=$(basename "$package")
    cp "$package" "$out/${name//:/.}"
    gpg --batch --yes --detach-sign --no-armor -u "$key" "$out/${name//:/.}"
  done
  repo-add --sign --key "$key" "$out/andromeda.db.tar.gz" "$out"/*.pkg.tar.zst
  if [[ $mode == --merge ]]; then
    while read -r name file; do
      repo-remove --sign --key "$key" "$out/andromeda.db.tar.gz" "$name"
      rm -f "$out/$file" "$out/$file.sig"
      echo "$file" >> "$out.dropped"
    done < <(replaced "$out/andromeda.db.tar.gz")
  elif [[ $(names | sort) != $(files_of "$out/$(index_file)" | sort) ]]; then
    echo "::error::repo-publish: pacman did not index every input package" >&2
    exit 1
  fi
  rm -f "$out"/*.old "$out"/*.old.sig
  # Release assets cannot be symlinks.
  for link in andromeda.db andromeda.db.sig andromeda.files andromeda.files.sig; do
    cp --remove-destination "$(readlink -f "$out/$link")" "$out/$link"
  done
  if [[ $mode == --exact && -f $src/install.sh ]]; then
    cp "$src/install.sh" "$src/andromeda-release.asc" "$out/"
  fi
}

merge_apt() {
  for deb in "$src"/*.deb; do
    name=$(basename "$deb")
    cp "$deb" "$out/${name//:/.}"
  done
  (
    cd "$out"
    if [[ $mode == --exact ]]; then
      dpkg-scanpackages . /dev/null > Packages
      files=$(files_of Packages)
      for deb in ./*.deb; do
        grep -qxF "$deb" <<< "$files" || rm "$deb"
      done
    else
      merge_apt_entries
    fi
    gzip -kf9 Packages
    apt-ftparchive release . > Release
    gpg --batch --yes --clearsign -u "$key" -o InRelease Release
    gpg --batch --yes --armor --detach-sign -u "$key" -o Release.gpg Release
  )
}

merge_apt_entries() {
    cp "$out.base/Packages" Packages.old
    # Old entries stay only when they still describe their file: apt reads the first entry of a version and rejects
    # a file of another size. This run's files and a republished file (another size) lose their old entry.
    id=$(gh api "repos/$repo/releases/tags/$release" -q .id)
    gh api --paginate "repos/$repo/releases/$id/assets?per_page=100" -q '.[] | "./\(.name) \(.size)"' > ours
    names | sed 's/$/ -1/' >> ours
    awk -v RS= -v FS='\n' -v ORS='\n\n' 'NR == FNR { for (i = 1; i <= NF; i++) { split($i, a, " "); size[a[1]] = a[2] }; next }
      { file = ""; bytes = ""
        for (i = 1; i <= NF; i++) { if ($i ~ /^Filename: /) file = substr($i, 11); if ($i ~ /^Size: /) bytes = substr($i, 7) }
        if (file in size && size[file] == bytes && !(file in seen)) { seen[file]; print } }' ours Packages.old > Packages.kept
    # --multiversion keeps the older entries; apt installs the highest version.
    { cat Packages.kept; echo; dpkg-scanpackages --multiversion . /dev/null; } | cat -s > Packages
    { replaced Packages; "$here/repo-check.py" apt Packages --older "$apt_versions"; } | sort -u > gone
    awk -v RS= -v ORS='\n\n' -v files="$(awk '{ print $2 }' gone)" \
      'BEGIN { split(files, n, "\n"); for (i in n) gone[n[i]] }
      { file = ""; k = split($0, f, "\n"); for (i = 1; i <= k; i++) if (f[i] ~ /^Filename: /) file = substr(f[i], 11)
        if (!(file in gone)) print }' \
      Packages > Packages.left
    mv Packages.left Packages
    awk '{ print $2 }' gone | tee -a "$out.dropped" | xargs -r rm -f
    rm Packages.old Packages.kept ours gone
}

# Entries another entry replaces outright ("<name> <file>"): the merge takes them out of the index.
replaced() { "$here/repo-check.py" "$kind" "$1" --replaced; }

# The names the index must list after the upload: this run's packages, less those a listed package replaces.
names() {
  touch "$out.dropped"
  _names | grep -vxFf "$out.dropped" || true
}
_names() {
  if [[ $kind == arch ]]; then
    for p in "$src"/*.pkg.tar.zst; do b=$(basename "$p"); echo "${b//:/.}"; done
  else
    for p in "$src"/*.deb; do b=$(basename "$p"); echo "./${b//:/.}"; done
  fi
}

files_of() {
  [[ -f $1 ]] || return 0
  if [[ $kind == arch ]]; then
    tar -xOzf "$1" --wildcards '*/desc' | awk '/^%FILENAME%$/{getline; print}'
  else
    awk '/^Filename: /{print $2}' "$1"
  fi
}

listed() {
  local index
  index=$(mktemp -d)
  gh release download "$release" -R "$repo" -D "$index" -p "$(index_file)"
  files_of "$index/$(index_file)"
  rm -rf "$index"
}

# GitHub caps a release at 1000 assets. Before the upload, package files that neither the published index nor the
# merged one lists are deleted: a client that synced the published index can still fetch what it lists.
prune() {
  local id keep asset name
  keep=$({ files_of "$out.base/$(index_file)"; files_of "$out/$(index_file)"; ls "$out"; } | sed 's|^\./||' | sort -u)
  if [[ -z $(files_of "$out/$(index_file)") ]]; then
    echo "::error::repo-publish: the merged index lists no package; nothing is pruned" >&2
    exit 1
  fi
  id=$(gh api "repos/$repo/releases/tags/$release" -q .id)
  gh api --paginate "repos/$repo/releases/$id/assets?per_page=100" -q '.[] | "\(.id) \(.name)"' |
    while read -r asset name; do
      case $kind:$name in
        arch:*.pkg.tar.zst | arch:*.pkg.tar.zst.sig | apt:*.deb) ;;
        *) continue ;;
      esac
      grep -qxF "${name%.sig}" <<< "$keep" && continue
      echo "repo-publish: pruning $name"
      gh api -X DELETE "repos/$repo/releases/assets/$asset" > /dev/null
    done
}

publish_exact() {
  local f packages=()
  exact_indexes=()
  gh release view "$release" -R "$repo" > /dev/null 2>&1 ||
    gh release create "$release" -R "$repo" --latest=false --target main --title "$release" --notes "Stable package repository." ||
    gh release view "$release" -R "$repo" > /dev/null
  prune
  pack_index
  for f in "$out"/*; do
    case ${f##*/} in
      *.pkg.tar.zst | *.pkg.tar.zst.sig | *.deb | install.sh | andromeda-release.asc) packages+=("$f") ;;
      *) exact_indexes+=("$f") ;;
    esac
  done
  # The signed recovery index only names packages whose upload has finished.
  gh release upload "$release" -R "$repo" --clobber "${packages[@]}"
  gh release upload "$release" -R "$repo" --clobber "$out.whole/index-$kind.gpg"
  gh release upload "$release" -R "$repo" --clobber "${exact_indexes[@]}"
}

read_exact() {
  local f patterns=()
  for f in "${exact_indexes[@]}"; do patterns+=(-p "${f##*/}"); done
  rm -rf "$out.readback"
  if ! gh release download "$release" -R "$repo" -D "$out.readback" "${patterns[@]}"; then return 1; fi
  for f in "${exact_indexes[@]}"; do cmp -s "$f" "$out.readback/${f##*/}" || return 1; done
}

# One run at a time per index.
if [[ ${PUBLISH:-true} == true ]]; then
  # shellcheck source=tools/publish-lock.sh
  source "$here/publish-lock.sh"
  trap publish_unlock EXIT
  publish_lock "repo-$kind-$release"
fi

# Unmet dependencies of an index, one per line; none for a missing index.
unmet() { [[ ! -f $1 ]] || "$(dirname "$0")/repo-check.py" "$kind" "$1" 2> /dev/null || true; }

for attempt in 1 2 3; do
  rm -rf "$out" "$out.whole" "$out.dropped"
  mkdir -p "$out" "$out.whole"
  if [[ $mode == --exact ]]; then exact_base; else fetch_index "$out.base"; fi
  "merge_$kind"
  # The upload must not leave an app without its libdesk: it fails on an unmet dependency the index did not have.
  # One it had already (an older release's drift) does not block a release that leaves it as it was or fixes it.
  if [[ $mode == --exact ]]; then
    "$here/repo-check.py" "$kind" "$out/$(index_file)" --include-debug
    [[ -n $(files_of "$out/$(index_file)") ]]
  else
    added=$(comm -13 <(unmet "$out.base/$(index_file)" | sort) <(unmet "$out/$(index_file)" | sort))
    if [[ -n $added ]]; then
      echo "::error::repo-publish: the merged index gets unmet dependencies:" >&2
      echo "$added" >&2
      exit 1
    fi
    kept=$(unmet "$out/$(index_file)")
    [[ -z $kept ]] || echo "::warning::repo-publish: the index still has unmet dependencies: $kept" >&2
  fi
  if [[ ${PUBLISH:-true} != true ]]; then
    echo "repo-publish: dry run, index in $out"
    exit 0
  fi
  if [[ $mode == --exact ]]; then
    publish_exact
    if read_exact; then
      echo "repo-publish: $kind index of $release matches the exact input"
      exit 0
    fi
    echo "repo-publish: the exact $kind index changed during upload; retrying ($attempt)" >&2
    continue
  fi
  prune
  pack_index
  gh release upload "$release" -R "$repo" --clobber "$out"/*
  gh release upload "$release" -R "$repo" --clobber "$out.whole/index-$kind.gpg"
  missing=$(comm -23 <(names | sort) <(listed | sort))
  if [[ -z $missing ]]; then
    echo "repo-publish: $kind index of $release lists this run's packages"
    exit 0
  fi
  echo "repo-publish: another run replaced the index (missing: $missing); merging again ($attempt)" >&2
done
echo "::error::repo-publish: the $kind index of $release still differs from the expected index" >&2
exit 1
