#!/usr/bin/env bash
# Checks tools/repo-publish.sh against a folder that stands in for the GitHub release, with a key made for the test:
# it merges only an index that the release key signed. Needs gpg, dpkg-dev and apt-utils; with repo-add and vercmp
# the pacman half runs too.
set -uo pipefail
publish=$(cd "$(dirname "$0")/.." && pwd)/repo-publish.sh
work=$(mktemp -d)
trap 'gpgconf --kill all; gpgconf --homedir "$work/theirs" --kill all; rm -rf "$work"' EXIT
export GNUPGHOME=$work/gnupg ASSETS=$work/assets GITHUB_REPOSITORY=test/desktop
mkdir -m 700 "$GNUPGHOME"
mkdir "$work/bin"
export PATH=$work/bin:$PATH
fail=0

cat > "$work/bin/gh" <<'GH'
#!/usr/bin/env bash
# The part of gh that repo-publish.sh uses. FULL=n: the upload is cut off after n files. KEEP=1: nothing is deleted.
set -euo pipefail
if [[ $1 == release ]]; then
  what=$2 dir=. patterns=() files=()
  shift 3
  while (($#)); do
    case $1 in
      -R) shift 2 ;;
      -D) dir=$2; shift 2 ;;
      -p) patterns+=("$2"); shift 2 ;;
      --clobber) shift ;;
      *) files+=("$1"); shift ;;
    esac
  done
  if [[ $what == download ]]; then
    got=
    mkdir -p "$dir"
    for p in "${patterns[@]}"; do [[ ! -f $ASSETS/$p ]] || { cp "$ASSETS/$p" "$dir/"; got=1; }; done
    [[ -n $got ]]
  else
    for f in "${files[@]}"; do
      if [[ -n ${FULL:-} ]]; then (($(cat "$ASSETS/../sent") < FULL)) || exit 1; echo $(($(cat "$ASSETS/../sent") + 1)) > "$ASSETS/../sent"; fi
      cp "$f" "$ASSETS/"
    done
  fi
  exit
fi
case "$*" in
  *"-X DELETE"*releases/assets/*) if [[ -n ${KEEP:-} ]]; then echo "unexpected end of JSON input" >&2; exit 1; fi; for a in "$@"; do [[ $a != */assets/* ]] || rm "$ASSETS/${a##*/}"; done ;;
  *"-X DELETE"*) ;;
  *releases/tags*) echo 1 ;;
  *'"\(.id) \(.name)"'*) for f in "$ASSETS"/*; do echo "${f##*/} ${f##*/}"; done ;;
  *'"./\(.name) \(.size)"'*) for f in "$ASSETS"/*; do echo "./${f##*/} $(stat -c %s "$f")"; done ;;
  *) echo 0000 ;;
esac
GH
printf '#!/bin/sh\n' > "$work/bin/sleep"
chmod +x "$work/bin"/*

key_of() {
  gpg --batch --passphrase '' --quick-gen-key "$1" ed25519 sign
  gpg --batch --armor --export-secret-keys "$1"
  gpg --batch --yes --delete-secret-and-public-key "$(gpg --list-keys --with-colons "$1" | awk -F: '/^fpr/ { print $10; exit }')"
}
RELEASE_GPG_KEY=$(key_of release 2> /dev/null) other=$(key_of other 2> /dev/null)
export RELEASE_GPG_KEY

deb() {
  local d
  d=$(mktemp -d "$work/deb.XXXX")
  mkdir "$d/DEBIAN"
  printf 'Package: %s\nVersion: %s\nArchitecture: all\nMaintainer: t\nDescription: t\n' "$1" "$2" > "$d/DEBIAN/control"
  mkdir -p "$3"
  dpkg-deb --root-owner-group -b "$d" "$3/$1_$2_all.deb" > /dev/null
}
run() {
  (cd "$work" && FULL=${FULL:-} "$publish" "$1" repo "$2") > "$work/log" 2>&1
}
listed() { awk '/^Package:/ { p = $2 } /^Version:/ { print p, $2 }' "$ASSETS/Packages" | sort | paste -sd,; }
expect() {
  if [[ $2 == "$3" ]]; then echo "pass $1"; else echo "FAIL $1: $3, not $2"; sed 's/^/  /' "$work/log"; fail=1; fi
}

if [[ ${1:-all} != arch ]]; then
mkdir "$ASSETS"
: > "$ASSETS/Packages"
deb one 1 "$work/a" && deb two 1 "$work/b" && deb three 1 "$work/c" && deb planted 9 "$work/p"
run apt "$work/a"
expect "a new repository starts from an empty index" "one 1" "$(listed)"
run apt "$work/b"
expect "a signed index is merged" "one 1,two 1" "$(listed)"
good=$work/good
cp -r "$ASSETS" "$good"

deb one 1 "$work/other" && mv "$work/other/one_1_all.deb" "$work/other/one-other_1_all.deb"
run apt "$work/other"
expect "another build of a listed version takes its place" "one 1,two 1 ./one-other_1_all.deb,./two_1_all.deb" \
  "$(listed) $(awk '/^Filename:/ { print $2 }' "$ASSETS/Packages" | sort | paste -sd,)"
cp "$work/a/"*.deb "$work/other/"
run apt "$work/other"
expect "both builds of one version are refused" "1 one 1,two 1" "$? $(listed)"
rm -rf "$ASSETS" && cp -r "$good" "$ASSETS"

# Somebody who can write to the release, without the key.
cp "$work/p"/*.deb "$ASSETS/"
(cd "$work/p" && dpkg-scanpackages . /dev/null 2> /dev/null) >> "$ASSETS/Packages"
cp -r "$ASSETS" "$work/bad"
run apt "$work/c"
expect "an entry nobody signed is not signed later" "one 1,three 1,two 1" "$(listed)"
expect "and its file goes" "" "$(ls "$ASSETS" | grep planted)"
grep -q '::warning::repo-publish: the published apt index' "$work/log"
expect "with a warning" 0 $?

rm -rf "$ASSETS" && cp -r "$work/bad" "$ASSETS" && rm "$ASSETS/index-apt.gpg"
before=$(cd "$ASSETS" && sha256sum ./*)
run apt "$work/c"
expect "without a signed index nothing is published" "1 $before" "$? $(cd "$ASSETS" && sha256sum ./*)"

# The same, with a list that another key signed.
theirs=$work/theirs
mkdir -m 700 "$theirs"
gpg --homedir "$theirs" --batch --quiet --import <<< "$other"
(
  cd "$ASSETS" || exit
  sum=$(sha256sum < Packages)
  printf 'SHA256:\n %s %s Packages\n' "${sum%% *}" "$(stat -c %s Packages)" |
    gpg --homedir "$theirs" --batch --yes --clearsign -o InRelease
) || exit 1
gpg --batch --quiet --import <<< "$(gpg --homedir "$theirs" --armor --export)"
run apt "$work/c"
expect "nor with the signature of another key" 1 $?

# Every place where an upload can stop.
for ((FULL = 0; FULL < 8; FULL++)); do
  rm -rf "$ASSETS" && cp -r "$good" "$ASSETS"
  echo 0 > "$work/sent"
  run apt "$work/c"
  FULL='' run apt "$work/c"
  expect "after an upload cut off at file $FULL the next one is whole" "0 one 1,three 1,two 1" "$? $(listed)"
done
unset FULL
fi

if [[ ${1:-all} != apt ]] && command -v repo-add > /dev/null && command -v vercmp > /dev/null; then
  pkg() {
    local d
    d=$(mktemp -d "$work/pkg.XXXX")
    printf 'pkgname = %s\npkgver = %s\npkgdesc = t\nsize = 1\narch = any\nbuilddate = 1\n' "$1" "$2" > "$d/.PKGINFO"
    mkdir -p "$3"
    tar -C "$d" --zstd -cf "$3/$1-$2-any.pkg.tar.zst" .PKGINFO
  }
  in_db() { tar -tzf "$ASSETS/andromeda.db.tar.gz" | grep -o '^[^/]*/$' | tr -d / | sort | paste -sd,; }
  pkg one 1-1 "$work/pa" && pkg two 1-1 "$work/pb" && pkg planted 9-1 "$work/pp"
  rm -rf "$ASSETS" "$work/seed" && mkdir "$ASSETS" "$work/seed"
  gpg --batch --quiet --import <<< "$RELEASE_GPG_KEY"
  (cd "$work/seed" && cp "$work/pa"/* . && repo-add --sign andromeda.db.tar.gz ./*.zst && cp ./* "$ASSETS/") > "$work/log" 2>&1
  run arch "$work/pb"
  expect "a signed pacman index is merged" "one-1-1,two-1-1" "$(in_db)"
  (cd "$work/seed" && cp "$ASSETS"/andromeda.*.tar.gz . && repo-add andromeda.db.tar.gz "$work/pp"/*.zst && cp andromeda.*.tar.gz "$ASSETS/") > "$work/log" 2>&1
  expect "(the planted one is there)" "one-1-1,planted-9-1,two-1-1" "$(in_db)"
  run arch "$work/pb"
  expect "a pacman entry nobody signed is not signed later" "one-1-1,two-1-1" "$(in_db)"
  mkdir "$work/arch-rebuild"
  cp "$work/pa/"*.zst "$work/arch-rebuild/one-rebuild-1-1-any.pkg.tar.zst"
  run arch "$work/arch-rebuild"
  expect "the Arch index holds one file for a rebuilt version" "0 one-1-1,two-1-1" "$? $(in_db)"
  pkg three 1-1 "$work/pc" && touch "$ASSETS/old-1-1-any.pkg.tar.zst"
  KEEP=1 run arch "$work/pc"
  expect "an old file GitHub does not delete holds nothing up" "0 one-1-1,three-1-1,two-1-1" "$? $(in_db)"
  run arch "$work/pc"
  expect "and the next upload deletes it" "0 " "$? $(ls "$ASSETS" | grep '^old-')"
fi
exit "$fail"
