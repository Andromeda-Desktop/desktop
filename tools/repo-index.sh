index_file() { if [[ $kind == arch ]]; then echo andromeda.db.tar.gz; else echo Packages; fi; }
index_files() { if [[ $kind == arch ]]; then echo andromeda.db.tar.gz andromeda.files.tar.gz; else echo Packages; fi; }

signed() {
  local status good
  status=$(gpg --batch --status-fd 3 "$@" 3>&1 > /dev/null 2>&1) || return 1
  good=$(awk '$2 == "VALIDSIG" { print $NF }' <<< "$status")
  [[ $good == "$key" ]]
}

signed_index() {
  local dir=$1 file sum bytes
  if [[ $kind == arch ]]; then
    for file in $(index_files); do signed --verify "$dir/$file.sig" "$dir/$file" || return 1; done
  else
    [[ -f $dir/Packages ]] || return 1
    signed --yes --output "$dir/Release.signed" --decrypt "$dir/InRelease" || return 1
    sum=$(sha256sum < "$dir/Packages") || return 1
    bytes=$(stat -c %s "$dir/Packages") || return 1
    awk -v sum="${sum%% *}" -v bytes="$bytes" '/^[^ ]/ { sha = $1 == "SHA256:" }
      sha && $1 == sum && $2 == bytes && $3 == "Packages" { found = 1 } END { exit !found }' "$dir/Release.signed"
  fi
}

download_index() {
  local dir=$1 file patterns=()
  if [[ $kind == arch ]]; then
    for file in $(index_files); do patterns+=(-p "$file" -p "$file.sig"); done
  else
    patterns=(-p Packages -p InRelease)
  fi
  gh release download "$release" -R "$repo" -D "$dir" "${patterns[@]}"
}
