#!/usr/bin/env bash
# Merges packages into a shared repository release and uploads it: the pacman repository or the apt repository of
# one base. The index keeps every other unit's entries: pacman the highest version of each package, apt the newest
# $apt_versions. Package files no index lists any more leave the release. After the upload it reads the index back;
# when another run replaced it in the meantime (its packages are missing), it merges again.
# The published index is merged only under the release key's signature: signing it again would vouch for whatever anyone
# with write access to the release put there. An upload that was cut off leaves an index and a signature that do not fit;
# index-arch.gpg or index-apt.gpg, uploaded alone after the rest, holds the index and its signature in one asset for that.
#   tools/repo-publish.sh arch RELEASE DIR      DIR holds *.pkg.tar.zst
#   tools/repo-publish.sh apt RELEASE DIR       DIR holds *.deb
#   tools/repo-publish.sh arch|apt RELEASE --status    reads the latest coordinated release with the public key
#   tools/repo-publish.sh arch|apt RELEASE --record    signs that this Early repository served the tested set
#   tools/repo-publish.sh apt repo --stable-ready SHA verifies the coherent signed Early set for all systems
# Env: GH_TOKEN, GITHUB_REPOSITORY, RELEASE_GPG_KEY; PUBLISH=false builds the merged index in ./repo-out only.
set -euo pipefail
kind=$1 release=$2
repo=${GITHUB_REPOSITORY:?}
out=$PWD/repo-out
here=$(dirname "$(realpath "$0")")
apt_versions=3
status=false
mode=$3
if [[ $mode == --status || $mode == --promote || $mode == --rollback || $mode == --stable-ready ]]; then
  gpg --batch --import "$here/../andromeda-release.asc" >&2
  key=$(gpg --show-keys --with-colons "$here/../andromeda-release.asc" | awk -F: '/^fpr/ && !found++ {print $10}')
  if [[ $mode == --status ]]; then
    status=true
  elif [[ $mode != --stable-ready && ${PUBLISH:-true} == true ]]; then
    gpg --batch --import <<< "$RELEASE_GPG_KEY" >&2
  fi
else
  [[ $mode == --record ]] || src=$(realpath "$3")
  gpg --batch --import <<< "$RELEASE_GPG_KEY" 2> /dev/null
  key=$(gpg --list-secret-keys --with-colons | awk -F: '/^fpr/ && !found++ {print $10}')
fi
coordinated=${RELEASE_COMMIT:-}

index_file() { if [[ $kind == arch ]]; then echo andromeda.db.tar.gz; else echo Packages; fi; }
index_files() { if [[ $kind == arch ]]; then echo andromeda.db.tar.gz andromeda.files.tar.gz; else echo Packages; fi; }
client_files() {
  if [[ $kind == arch ]]; then
    echo andromeda.db{,.sig,.tar.gz,.tar.gz.sig} andromeda.files{,.sig,.tar.gz,.tar.gz.sig}
  else
    echo Packages Packages.gz Release Release.gpg InRelease
  fi
}

# gpg --verify or --decrypt ("$@") finds one good signature, and it is the release key's.
signed() {
  local status good
  status=$(gpg --batch --status-fd 3 "$@" 3>&1 > /dev/null 2>&1) || return 1
  good=$(awk '$2 == "VALIDSIG" { print $NF }' <<< "$status")
  [[ $good == "$key" ]]
}

# The published index files in $1 are the ones the release key signed. An index without a package needs no signature:
# that is how a new repository starts.
published() {
  local dir=$1 file sum
  if [[ $kind == arch ]]; then
    for file in $(index_files); do signed --verify "$dir/$file.sig" "$dir/$file" || return 1; done
  else
    [[ -f $dir/Packages ]] || return 1
    ! grep -q '[^[:space:]]' "$dir/Packages" || {
      signed --yes --output "$dir/Release.signed" --decrypt "$dir/InRelease" || return 1
      sum=$(sha256sum < "$dir/Packages") sum=${sum%% *}
      awk -v sum="$sum" '/^[^ ]/ { sha = $1 == "SHA256:" } sha && $1 == sum && $3 == "Packages" { found = 1 } END { exit !found }' \
        "$dir/Release.signed"
    }
  fi
}

clients_match() {
  local dir=$1 stem
  if [[ $kind == arch ]]; then
    for stem in andromeda.db andromeda.files; do
      cmp -s "$dir/$stem" "$dir/$stem.tar.gz" && cmp -s "$dir/$stem.sig" "$dir/$stem.tar.gz.sig" || return 1
    done
  elif [[ -s $dir/Packages ]]; then
    gzip -dc "$dir/Packages.gz" | cmp -s "$dir/Packages" - || return 1
    # A clear signature leaves out the last line break.
    [[ $(< "$dir/Release") == "$(< "$dir/Release.signed")" ]] && signed --verify "$dir/Release.gpg" "$dir/Release" || return 1
  fi
}

whole_index_matches() {
  local dir=$1 file
  [[ -s $dir/index.tar ]] || return 1
  for file in $(index_files); do
    tar -xOf "$dir/index.tar" "$file" | cmp -s "$dir/$file" - || return 1
  done
}

# Puts the published index files into $1, or ends the run. The dry runs hold no lock, so they can meet an upload.
fetch_index() {
  local dir=$1 try file whole=false patterns=()
  recovered=false
  for file in $(client_files); do patterns+=(-p "$file"); done
  for try in 1 2 3 4; do
    rm -rf "$dir" && mkdir -p "$dir"
    gh release download "$release" -R "$repo" -D "$dir" "${patterns[@]}" 2> /dev/null || true
    if published "$dir" && { [[ $status == false && -z $coordinated ]] || clients_match "$dir"; }; then
      whole=true
      break
    fi
    if [[ $release == debian && ! -f $dir/Packages ]]; then
      local view
      if view=$(gh api "repos/$repo/releases/tags/$release" 2>&1); then
        if jq -e '.assets | length == 0' <<< "$view" > /dev/null; then
          touch "$dir/Packages"
          return
        fi
      elif [[ $view == *'(HTTP 404)'* ]]; then
        touch "$dir/Packages"
        return
      fi
    fi
    ((try == 4)) || sleep 20
  done
  if gh release download "$release" -R "$repo" -D "$dir" -p "index-$kind.gpg" 2> /dev/null &&
    signed --output "$dir/index.tar" --decrypt "$dir/index-$kind.gpg"; then
    tar -xOf "$dir/index.tar" coordinated-release > "$dir/coordinated-release" 2> /dev/null || rm -f "$dir/coordinated-release"
  else
    rm -f "$dir/index.tar"
  fi
  [[ $whole == false ]] || return 0
  if [[ -s $dir/index.tar ]] && read -ra patterns < <(index_files) &&
    tar -xf "$dir/index.tar" -C "$dir" --no-same-owner "${patterns[@]}"; then
    recovered=true
    echo "::warning::repo-publish: the published $kind index of $release does not fit its signature; merging into the last whole one" >&2
    return 0
  fi
  echo "::error::repo-publish: the published $kind index of $release is not signed by the release key; nothing is merged" >&2
  exit 1
}

# Standard input under the release key's signature, as one file.
sign() { gpg --batch --yes --sign -u "$key" -o "$1"; }

# The new index files under one signature, in one asset.
pack_index() {
  local dir=$1 dest=${2:-$out.whole/index-$kind.gpg} files
  read -ra files <<< "${3:-$(index_files)}"
  [[ ! -s $dir/coordinated-release ]] || files+=(coordinated-release)
  tar -cf - -C "$dir" "${files[@]}" | sign "$dest"
}

published_fact() {
  if [[ -s $1/coordinated-release ]]; then head -n1 "$1/coordinated-release"; fi
}

record_coordinated() {
  local dir=$1 fact=$2
  printf '%s\n' "$fact" > "$dir/coordinated-release"
  if [[ -n ${RELEASE_FILES:-} ]]; then
    jq -cn --arg repository "$kind/$release" --arg run "$RELEASE_RUN" --arg install "$RELEASE_INSTALL" \
      --slurpfile files "$RELEASE_FILES" \
      '{repository: $repository, run: $run, install: $install, packages: $files[0]}' >> "$dir/coordinated-release"
  fi
}

last_release() {
  local dir=$1 versions refs core libdesk have_commit have_core have_libdesk commit tag newest= newest_core= newest_libdesk=
  local cores libdesks
  local -A tags=()
  versions=$("$here/repo-check.py" "$kind" "$dir/$(index_file)" --release-versions)
  cores=$(awk '$1 == "andromeda" {print $2}' <<< "$versions" | sort -rVu)
  libdesks=$(awk '$1 == "andromeda-libdesk" {print $2}' <<< "$versions" | sort -rVu)
  [[ -n $cores && -n $libdesks ]] || return 0
  refs=$(git ls-remote --tags origin 'refs/tags/v[0-9]*' 'refs/tags/libdesk-v[0-9]*')
  while read -r commit tag; do
    [[ -n $tag ]] || continue
    tag=${tag#refs/tags/}
    tags[${tag%\^\{\}}]=$commit
  done <<< "$refs"
  # The signed record survives standalone releases whose entries supersede one of its versions.
  if [[ -s $dir/coordinated-release ]]; then
    read -r have_commit have_core have_libdesk < "$dir/coordinated-release"
    if [[ -n $have_commit && $have_commit == "${tags[v$have_core]:-}" && $have_commit == "${tags[libdesk-v$have_libdesk]:-}" &&
          $(printf '%s\n' "$have_core" "$cores" | sort -rV | head -n1) == "${cores%%$'\n'*}" &&
          $(printf '%s\n' "$have_libdesk" "$libdesks" | sort -rV | head -n1) == "${libdesks%%$'\n'*}" ]]; then
      newest=$have_commit newest_core=$have_core newest_libdesk=$have_libdesk
    fi
  fi
  for core in $cores; do
    commit=${tags[v$core]:-}
    [[ -n $commit ]] || continue
    for libdesk in $libdesks; do
      [[ $commit == "${tags[libdesk-v$libdesk]:-}" ]] || continue
      if [[ -z $newest || $(printf '%s\n' "$newest_core" "$core" | sort -V | tail -n1) == "$core" ]]; then
        newest=$commit newest_core=$core newest_libdesk=$libdesk
      fi
      break 2
    done
  done
  [[ -z $newest ]] || printf '%s %s %s\n' "$newest" "$newest_core" "$newest_libdesk"
}

merge_arch() {
  local file package name dropped patterns=()
  if [[ ${exact:-false} == false ]]; then
    for file in $(index_files); do cp "$out.base/$file" "$out/"; done
  fi
  # GitHub rewrites ':' in asset names (the epoch); pacman reads the version from inside the package.
  if [[ -n $coordinated ]]; then
    for package in "$src"/*.pkg.tar.zst; do
      name=${package##*/}
      patterns+=(-p "${name//:/.}.sig")
    done
    gh release download "$release" -R "$repo" -D "$out" "${patterns[@]}" 2> /dev/null || true
  fi
  for package in "$src"/*.pkg.tar.zst; do
    name=${package##*/}
    name=${name//:/.}
    cp "$package" "$out/$name"
    if [[ -f $out/$name.sig ]]; then
      signed --verify "$out/$name.sig" "$out/$name" ||
        { echo "::error::$release/$name.sig does not sign this package with the release key" >&2; return 1; }
    else
      gpg --batch --yes --detach-sign --no-armor -u "$key" "$out/$name"
    fi
  done
  repo-add --sign --key "$key" "$out/andromeda.db.tar.gz" "$out"/*.pkg.tar.zst
  dropped=$(replaced "$out/andromeda.db.tar.gz")
  while read -r name file; do
    [[ -n $name ]] || continue
    repo-remove --sign --key "$key" "$out/andromeda.db.tar.gz" "$name"
    rm -f "$out/$file" "$out/$file.sig"
    echo "$file" >> "$out.dropped"
  done <<< "$dropped"
  rm -f "$out"/*.old "$out"/*.old.sig
  # Release assets cannot be symlinks.
  for link in andromeda.db andromeda.db.sig andromeda.files andromeda.files.sig; do
    cp --remove-destination "$(readlink -f "$out/$link")" "$out/$link"
  done
}

merge_apt() {
  local deb name id
  for deb in "$src"/*.deb; do
    name=$(basename "$deb")
    cp "$deb" "$out/${name//:/.}"
  done
  (
    cd "$out"
    cp "$out.base/Packages" Packages.old
    # Old entries stay only when they still describe their file: apt reads the first entry of a version and rejects
    # a file of another size. This run's files and a republished file (another size) lose their old entry.
    : > ours
    if [[ -s Packages.old ]]; then
      id=$(gh api "repos/$repo/releases/tags/$release" -q .id)
      gh api --paginate "repos/$repo/releases/$id/assets?per_page=100" -q '.[] | "./\(.name) \(.size)"' > ours
    fi
    names | sed 's/$/ -1/' >> ours
    awk -v RS= -v FS='\n' -v ORS='\n\n' 'NR == FNR { for (i = 1; i <= NF; i++) { split($i, a, " "); size[a[1]] = a[2] }; next }
      { file = ""; bytes = ""
        for (i = 1; i <= NF; i++) { if ($i ~ /^Filename: /) file = substr($i, 11); if ($i ~ /^Size: /) bytes = substr($i, 7) }
        if (file in size && size[file] == bytes && !(file in seen)) { seen[file]; print } }' ours Packages.old > Packages.kept
    dpkg-scanpackages --multiversion . /dev/null > Packages.new
    "$here/repo-check.py" apt Packages.new --merge-builds Packages.kept > Packages
    { replaced Packages; "$here/repo-check.py" apt Packages --older "$apt_versions"; } | sort -u > gone
    awk -v RS= -v ORS='\n\n' -v files="$(awk '{ print $2 }' gone)" \
      'BEGIN { split(files, n, "\n"); for (i in n) gone[n[i]] }
      { file = ""; k = split($0, f, "\n"); for (i = 1; i <= k; i++) if (f[i] ~ /^Filename: /) file = substr(f[i], 11)
        if (!(file in gone)) print }' \
      Packages > Packages.left
    mv Packages.left Packages
    awk '{ print $2 }' gone | tee -a "$out.dropped" | xargs -r rm -f
    rm Packages.old Packages.new Packages.kept ours gone
    gzip -kf9 Packages
    apt-ftparchive release . > Release
    gpg --batch --yes --clearsign -u "$key" -o InRelease Release
    gpg --batch --yes --armor --detach-sign -u "$key" -o Release.gpg Release
  )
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
# merged one lists are deleted: a client that synced the published index can still fetch what it lists. A file GitHub
# does not delete stays for the next upload to delete, and this one goes on.
prune() {
  local id keep asset name assets answer try
  keep=$({ files_of "$out.base/$(index_file)"; files_of "$out/$(index_file)"; ls "$out"; } | sed 's|^\./||' | sort -u)
  if [[ -z $(files_of "$out/$(index_file)") ]]; then
    echo "::error::repo-publish: the merged index lists no package; nothing is pruned" >&2
    exit 1
  fi
  for try in 1 2 3; do
    if id=$(gh api "repos/$repo/releases/tags/$release" -q .id) &&
      assets=$(gh api --paginate "repos/$repo/releases/$id/assets?per_page=100" -q '.[] | "\(.id) \(.name)"'); then
      break
    fi
    ((try < 3)) || return 1
    sleep 5
  done
  while read -r asset name; do
    case $kind:$name in
      arch:*.pkg.tar.zst | arch:*.pkg.tar.zst.sig | apt:*.deb) ;;
      *) continue ;;
    esac
    grep -qxF "${name%.sig}" <<< "$keep" && continue
    echo "repo-publish: pruning $name"
    for try in 1 2 3; do
      answer=$(gh api -X DELETE "repos/$repo/releases/assets/$asset" 2>&1) && break
      # An earlier try deleted it, though its answer was cut off.
      [[ $answer != *'(HTTP 404)'* ]] || break
      if ((try == 3)); then
        echo "::warning::repo-publish: $name stays until the next upload: $answer" >&2
      else
        sleep 5
      fi
    done
  done <<< "$assets"
}

if [[ $mode == --promote || $mode == --rollback || $mode == --record || $mode == --stable-ready ]]; then
  # shellcheck source=tools/repo-stable.sh
  source "$here/repo-stable.sh"
  case $mode in
    --record) stable_publish_record ;;
    --stable-ready) stable_ready "$4" ;;
    *) stable_change "$4" ;;
  esac
  exit
fi

# The planner reads the same verified index and recovery record as the publisher.
if [[ $status == true ]]; then
  # shellcheck source=tools/repo-stable.sh
  source "$here/repo-stable.sh"
  fetch_index "$out.base"
  last=$(last_release "$out.base")
  printf '%s\n' "$last"
  if [[ $recovered == true ]] || { [[ -n $last ]] &&
    { [[ $last != "$(published_fact "$out.base")" ]] || ! whole_index_matches "$out.base" || stable_unrecorded "$out.base"; }; }; then
    echo recover
  fi
  exit 0
fi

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
  fetch_index "$out.base"
  last=$(last_release "$out.base")
  if [[ -n $coordinated && -n $last ]]; then
    read -r published_commit _ _ <<< "$last"
    git cat-file -e "$published_commit^{commit}" 2> /dev/null || git fetch origin "$published_commit"
    if [[ $published_commit == "$coordinated" && $recovered == false ]]; then
      fact=$(published_fact "$out.base")
      repair=false record=false
      if [[ $last != "$fact" ]]; then record=true; fi
      if [[ -n ${RELEASE_FILES:-} ]]; then
        "$here/repo-check.py" "$kind" "$out.base/$(index_file)" --contains-assets "$RELEASE_FILES"
        if [[ $record == true || -z $(sed -n '2p' "$out.base/coordinated-release") ]]; then
          record=true
        else
          cmp -s <(jq -c . "$RELEASE_FILES") <(sed -n '2p' "$out.base/coordinated-release" | jq -c '.packages') ||
            { echo "::error::repo-publish: tested files differ from the published coordinated record" >&2; exit 1; }
        fi
      fi
      if [[ $record == true ]] || ! whole_index_matches "$out.base"; then repair=true; fi
      if [[ ${PUBLISH:-true} == true && $repair == true ]]; then
        if [[ $record == true ]]; then record_coordinated "$out.base" "$last"; fi
        pack_index "$out.base"
        gh release upload "$release" -R "$repo" --clobber "$out.whole/index-$kind.gpg"
      fi
      echo "repo-publish: $release/$kind already published $coordinated"
      [[ -z ${RELEASE_GATE_RESULT:-} ]] || echo published > "$RELEASE_GATE_RESULT"
      exit 0
    fi
    if git merge-base --is-ancestor "$coordinated" "$published_commit" && [[ $published_commit != "$coordinated" ]]; then
      echo "repo-publish: $release/$kind already advanced to $published_commit"
      [[ -z ${RELEASE_GATE_RESULT:-} ]] || echo superseded > "$RELEASE_GATE_RESULT"
      exit 0
    fi
    git merge-base --is-ancestor "$published_commit" "$coordinated" ||
      { echo "::error::repo-publish: $coordinated does not descend from $published_commit" >&2; exit 1; }
  fi
  "merge_$kind"
  if [[ -n $coordinated ]]; then
    "$here/repo-check.py" "$kind" "$out/$(index_file)" --no-downgrade "$out.base/$(index_file)"
    if [[ -n ${RELEASE_FILES:-} ]]; then
      "$here/repo-check.py" "$kind" "$out/$(index_file)" --contains-assets "$RELEASE_FILES"
    fi
    versions=$("$here/repo-check.py" "$kind" "$out/$(index_file)" --release-versions | sort -k2rV)
    [[ $(awk '$1 == "andromeda" && !seen++ {print $2}' <<< "$versions") == "$RELEASE_CORE" &&
       $(awk '$1 == "andromeda-libdesk" && !seen++ {print $2}' <<< "$versions") == "$RELEASE_LIBDESK" ]] ||
      { echo "::error::repo-publish: the merged index does not serve both planned versions" >&2; exit 1; }
  fi
  # The upload must not leave an app without its libdesk: it fails on an unmet dependency the index did not have.
  # One it had already (an older release's drift) does not block a release that leaves it as it was or fixes it.
  added=$(comm -13 <(unmet "$out.base/$(index_file)" | sort) <(unmet "$out/$(index_file)" | sort))
  if [[ -n $added ]]; then
    echo "::error::repo-publish: the merged index gets unmet dependencies:" >&2
    echo "$added" >&2
    exit 1
  fi
  kept=$(unmet "$out/$(index_file)")
  [[ -z $kept ]] || echo "::warning::repo-publish: the index still has unmet dependencies: $kept" >&2
  if [[ ${PUBLISH:-true} != true ]]; then
    echo "repo-publish: dry run, merged index in $out"
    exit 0
  fi
  prune
  if [[ -n $coordinated ]]; then
    if [[ ! -s $out.base/index.tar ]]; then
      if [[ -n $last ]]; then printf '%s\n' "$last" > "$out.base/coordinated-release"; fi
      pack_index "$out.base"
      gh release upload "$release" -R "$repo" --clobber "$out.whole/index-$kind.gpg"
    fi
    # shellcheck source=tools/release-assets.sh
    source "$here/release-assets.sh"
    shopt -s nullglob
    release_assets "$release" "$out"/*.deb "$out"/*.pkg.tar.zst "$out"/*.pkg.tar.zst.sig
    index_assets=()
    for file in $(client_files); do index_assets+=("$out/$file"); done
    gh release upload "$release" -R "$repo" --clobber "${index_assets[@]}"
    shopt -u nullglob
  else
    gh release upload "$release" -R "$repo" --clobber "$out"/*
  fi
  if [[ -n $coordinated ]]; then
    patterns=()
    for file in $(client_files); do patterns+=(-p "$file"); done
    gh release download "$release" -R "$repo" -D "$out.whole" "${patterns[@]}"
    verified=true
    for file in $(client_files); do cmp -s "$out/$file" "$out.whole/$file" || verified=false; done
    missing=$(comm -23 <(names | sort) <(files_of "$out.whole/$(index_file)" | sort))
  else
    verified=true
    missing=$(comm -23 <(names | sort) <(listed | sort))
  fi
  if [[ $verified == true && -z $missing ]]; then
    if [[ -n $coordinated ]]; then
      record_coordinated "$out" "$coordinated $RELEASE_CORE $RELEASE_LIBDESK"
    elif [[ -s $out.base/coordinated-release ]]; then
      cp "$out.base/coordinated-release" "$out/coordinated-release"
    elif [[ -n $last ]]; then
      record_coordinated "$out" "$last"
    fi
    pack_index "$out"
    gh release upload "$release" -R "$repo" --clobber "$out.whole/index-$kind.gpg"
    echo "repo-publish: $kind index of $release lists this run's packages"
    exit 0
  fi
  echo "repo-publish: another run replaced the index (missing: $missing); merging again ($attempt)" >&2
done
echo "::error::repo-publish: the $kind index of $release still misses this run's packages" >&2
exit 1
