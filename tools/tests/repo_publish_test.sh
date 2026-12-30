#!/usr/bin/env bash
# Checks tools/repo-publish.sh against a folder that stands in for the GitHub release, with a key made for the test:
# it merges only an index that the release key signed. Needs gpg, dpkg-dev and apt-utils; with repo-add and vercmp
# the pacman half runs too.
set -uo pipefail
publish=$(cd "$(dirname "$0")/.." && pwd)/repo-publish.sh
work=$(mktemp -d)
trap 'gpgconf --kill all; gpgconf --homedir "$work/theirs" --kill all; rm -rf "$work"' EXIT
export GNUPGHOME=$work/gnupg ASSETS=$work/assets STATE=$work GITHUB_REPOSITORY=test/desktop
mkdir -m 700 "$GNUPGHOME"
mkdir "$work/bin"
export PATH=$work/bin:$PATH
fail=0

cat > "$work/bin/gh" <<'GH'
#!/usr/bin/env bash
# The part of gh that repo-publish.sh uses. FULL=n: the upload is cut off after n files.
set -euo pipefail
if [[ $1 == release ]]; then
  what=$2 dir=. patterns=() files=()
  case $what in
    view) [[ -d $ASSETS ]]; exit ;;
    create) [[ " $* " == *' --latest=false '* ]] && mkdir "$ASSETS"; exit ;;
  esac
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
    if [[ ${HOLD:-} == yes && ! -e $STATE/held-upload ]]; then
      touch "$STATE/held-upload"
      echo upload > "$STATE/first-ready"
      read -r _ < "$STATE/first-go"
    fi
    for f in "${files[@]}"; do
      if [[ -n ${FULL:-} ]]; then (($(cat "$ASSETS/../sent") < FULL)) || exit 1; echo $(($(cat "$ASSETS/../sent") + 1)) > "$ASSETS/../sent"; fi
      cp "$f" "$ASSETS/"
    done
  fi
  exit
fi
case "$*" in
  *git/commits\ -f*) mine=$(mktemp "$STATE/commit.XXXXXX"); echo "${mine##*/}" ;;
  *git/commits/*) date -u +%FT%TZ ;;
  *'-X DELETE '*git/refs/locks/*) rm "$STATE/lock" ;;
  *git/refs\ -f\ ref=refs/locks/*) mine=${@: -1}; (set -C; printf '%s\n' "${mine#sha=}" > "$STATE/lock") 2> /dev/null ;;
  *git/ref/locks/*) cat "$STATE/lock" ;;
  *"-X DELETE"*releases/assets/*) for a in "$@"; do [[ $a != */assets/* ]] || rm "$ASSETS/${a##*/}"; done ;;
  *"-X DELETE"*) ;;
  *--include*releases/tags*)
    if [[ ${WAIT_LOCK:-} == yes && ! -e $STATE/second-waited ]]; then
      echo bypassed > "$STATE/second-ready"
      read -r _ < "$STATE/second-go"
    fi
    if [[ -d $ASSETS ]]; then printf 'HTTP/2 200\r\n\r\n{"id":1}\n'; else printf 'HTTP/2 404\r\n\r\n{}\n'; exit 1; fi ;;
  *releases/tags*) echo 1 ;;
  *' .[].name') for f in "$ASSETS"/*; do [[ ! -f $f ]] || echo "${f##*/}"; done ;;
  *'"\(.id) \(.name)"'*) for f in "$ASSETS"/*; do echo "${f##*/} ${f##*/}"; done ;;
  *'"./\(.name) \(.size)"'*) for f in "$ASSETS"/*; do echo "./${f##*/} $(stat -c %s "$f")"; done ;;
  *) echo 0000 ;;
esac
GH
cat > "$work/bin/sleep" <<'SH'
#!/usr/bin/env bash
if [[ $1 == 15 && ${WAIT_LOCK:-} == yes ]]; then
  touch "$STATE/second-waited"
  echo waiting > "$STATE/second-ready"
  read -r _ < "$STATE/second-go"
fi
SH
chmod +x "$work/bin"/*

key_of() {
  gpg --batch --passphrase '' --quick-gen-key "$1" ed25519 sign
  gpg --batch --armor --export-secret-keys "$1"
  gpg --batch --yes --delete-secret-and-public-key "$(gpg --list-keys --with-colons "$1" | awk -F: '/^fpr/ { print $10; exit }')"
}
RELEASE_GPG_KEY=$(key_of release 2> /dev/null) && other=$(key_of other 2> /dev/null) || exit 1
export RELEASE_GPG_KEY

deb() {
  local d
  d=$(mktemp -d "$work/deb.XXXX")
  mkdir "$d/DEBIAN"
  printf 'Package: %s\nVersion: %s\nArchitecture: all\nMaintainer: t\nDescription: t\n' "$1" "$2" > "$d/DEBIAN/control"
  if [[ -n ${4:-} ]]; then printf 'Depends: %s\n' "$4" >> "$d/DEBIAN/control"; fi
  mkdir -p "$3"
  dpkg-deb --root-owner-group -b "$d" "$3/$1_$2_all.deb" > /dev/null
}
run() {
  local system=$1 dir=$2
  shift 2
  (cd "$work/${RUN_DIR:-.}" && FULL=${FULL:-} "$publish" "$system" repo "$dir" "$@") > "$work/${RUN_DIR:-.}/log" 2>&1
}
listed() { awk '/^Package:/ { p = $2 } /^Version:/ { print p, $2 }' "$ASSETS/Packages" | sort | paste -sd,; }
expect() {
  if [[ $2 == "$3" ]]; then echo "pass $1"; else echo "FAIL $1: $3, not $2"; sed 's/^/  /' "$work/log"; fail=1; fi
}

exact_cases() {
  local system=$1 build=$2 index=$3 v=$4 new=$5 old_list=$6 new_list=$7 broken_list=$8
  local first second first_status second_status marker lock_event lower_list
  rm -rf "$ASSETS" "$work/exact-old" "$work/exact-new" "$work/exact-broken"
  "$build" old "$v" "$work/exact-old"
  "$build" new "$new" "$work/exact-new"
  "$build" new "$v" "$work/exact-lower"
  "$build" old "$v" "$work/exact-broken" andromeda-never
  if [[ $system == apt ]]; then "$build" new "$v" "$work/exact-new"; fi

  PUBLISH=false run "$system" "$work/exact-old" --exact
  expect "$system exact dry run can start with no release" 0 $?
  [[ ! -e $ASSETS && ! -e $STATE/lock ]]
  expect "$system exact dry run changes no release" 0 $?
  run "$system" "$work/exact-old" --exact
  expect "$system exact creates a release with Latest disabled" "0 $old_list" "$? $("$index")"
  run "$system" "$work/exact-new" --exact
  expect "$system exact drops old entries and keeps the newest version" "0 $new_list" "$? $("$index")"
  run "$system" "$work/exact-new" --exact
  expect "$system exact prunes files no retained index uses" '' "$(find "$ASSETS" -name 'old[-_]*' -print)"
  if [[ $system == arch ]]; then lower_list=new-$v; else lower_list="new $v"; fi
  run "$system" "$work/exact-lower" --exact
  expect "$system exact accepts an older version from a frozen run" "0 $lower_list" "$? $("$index")"

  if [[ $system == arch ]]; then
    mkdir "$work/exact-seed"
    (cd "$work/exact-seed" && repo-add -s andromeda.db.tar.gz "$work/exact-broken/"*.zst &&
      cp -L andromeda.* "$ASSETS/") > "$work/log" 2>&1
  else
    (cd "$work/exact-broken" && dpkg-scanpackages . /dev/null > Packages && apt-ftparchive release . > "$work/Release" &&
      gpg --batch --yes --clearsign -o "$ASSETS/InRelease" "$work/Release" && cp Packages "$ASSETS/") > "$work/log" 2>&1
  fi
  expect "$system exact test seeds an already unmet signed index" "0 $broken_list" "$? $("$index")"
  run "$system" "$work/exact-broken" --exact
  expect "$system exact refuses an already unmet dependency" "1 $broken_list" "$? $("$index")"
  grep -q 'needs andromeda-never' "$work/log"
  expect "$system exact reports the unmet dependency" 0 $?
  if [[ $system == apt ]]; then
    deb old-dbgsym 1 "$work/exact-debug" 'old (= 0)'
    cp "$work/exact-old/"*.deb "$work/exact-debug/"
    run apt "$work/exact-debug" --exact
    expect 'apt exact checks debug packages too' 1 $?
    grep -q 'old-dbgsym 1 needs old = 0' "$work/log"
    expect 'apt exact reports the debug package version conflict' 0 $?
  fi

  rm -rf "$ASSETS"
  echo 0 > "$work/sent"
  if [[ $system == arch ]]; then marker=4; else marker=3; fi
  FULL=$marker run "$system" "$work/exact-new" --exact
  expect "$system exact upload is interrupted inside public indexes" "1 $marker" "$? $(cat "$work/sent")"
  run "$system" "$work/exact-new" --exact
  expect "$system exact repairs a partial first upload" "0 $new_list" "$? $("$index")"
  grep -q 'using the last whole one' "$work/log"
  expect "$system exact authenticates the recovery index" 0 $?

  mkdir -p "$work/first" "$work/second"
  rm -f "$work/held-upload" "$work/second-waited"
  rm -f "$work/first-ready" "$work/first-go" "$work/second-ready" "$work/second-go"
  mkfifo "$work/first-ready" "$work/first-go" "$work/second-ready" "$work/second-go"
  HOLD=yes RUN_DIR=first run "$system" "$work/exact-old" --exact & first=$!
  read -r _ < "$work/first-ready"
  WAIT_LOCK=yes RUN_DIR=second run "$system" "$work/exact-new" --exact & second=$!
  read -r lock_event < "$work/second-ready"
  expect "$system second exact writer attempts to take the lock" waiting "$lock_event"
  expect "$system second exact writer waits before changing the index" "$new_list" "$("$index")"
  echo go > "$work/first-go"
  wait "$first"; first_status=$?
  expect "$system first exact writer finishes while the second waits" "0 $old_list" "$first_status $("$index")"
  echo go > "$work/second-go"
  wait "$second"; second_status=$?
  expect "$system second exact writer finishes after taking the lock" "0 $new_list" "$second_status $("$index")"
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
(cd "$ASSETS" && rm InRelease && apt-ftparchive release . > "$work/Release" && gpg --homedir "$theirs" --batch --clearsign -o InRelease "$work/Release")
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
exact_cases apt deb listed 1 2 'old 1' 'new 2' 'old 1'
fi

if [[ ${1:-all} != apt ]] && command -v repo-add > /dev/null && command -v vercmp > /dev/null; then
  pkg() {
    local d
    d=$(mktemp -d "$work/pkg.XXXX")
    printf 'pkgname = %s\npkgver = %s\npkgdesc = t\nsize = 1\narch = any\nbuilddate = 1\n' "$1" "$2" > "$d/.PKGINFO"
    if [[ -n ${4:-} ]]; then printf 'depend = %s\n' "$4" >> "$d/.PKGINFO"; fi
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
  exact_cases arch pkg in_db 1-1 2-1 old-1-1 new-2-1 old-1-1
fi
exit "$fail"
