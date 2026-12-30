#!/usr/bin/env bash
# Checks tools/mac-manifest.sh with two releases that publish the same app at once, against a folder that stands in for
# GitHub, with a key made for the test: the newer version stays, and the zip, the manifest and its signature belong
# together. Also a lock that a dead run left behind. Needs gpg and jq.
set -uo pipefail
manifest=$(cd "$(dirname "$0")/.." && pwd)/mac-manifest.sh
work=$(mktemp -d)
trap 'gpgconf --kill all; rm -rf "$work"' EXIT
export GNUPGHOME=$work/gnupg GITHUB_REPOSITORY=test/desktop HUB=$work/hub
mkdir -m 700 "$GNUPGHOME"
mkdir "$work/bin"
export PATH=$work/bin:$PATH
name=Andromeda-Terminal-macos-arm64
fail=0

cat > "$work/bin/gh" <<'GH'
#!/usr/bin/env bash
# The part of gh that mac-manifest.sh uses. A ref is created and moved in one step, as on GitHub. Whoever reads the
# manifest waits up to a second for the other run to read it too; the run with SLOW=1 uploads after the other.
set -euo pipefail
log() { echo "$VERSION $*" >> "$HUB/log"; }
if [[ $1 == release ]]; then
  what=$2
  shift 3
  case $what in
    view) ls "$HUB/assets" ;;
    download)
      while (($#)); do case $1 in -p) p=$2; shift ;; -D) d=$2; shift ;; esac; shift; done
      mkdir -p "$d"
      cp "$HUB/assets/$p" "$d/"
      log read
      touch "$HUB/read.$VERSION"
      for _ in $(seq 20); do (($(ls "$HUB"/read.* | wc -l) < 2)) || break; command sleep 0.05; done
      ;;
    upload)
      [[ -z ${SLOW:-} ]] || command sleep 0.3
      while (($#)); do case $1 in -R) shift ;; --clobber) ;; *) cp "$1" "$HUB/assets/"; log "put ${1##*.}" ;; esac; shift; done
      ;;
  esac
  exit
fi
arg() { local a; for a in "${args[@]}"; do [[ $a != "$1="* ]] || echo "${a#*=}"; done; }
args=("$@")
case "$*" in
  *git/trees*) echo tree ;;
  *'/git/commits -f'*)
    sha=$VERSION.$RANDOM$RANDOM
    date -u +%FT%TZ > "$HUB/commits/$sha"
    arg 'parents[]' > "$HUB/parents/$sha"
    echo "$sha"
    ;;
  *git/commits/*) cat "$HUB/commits/$(grep -o 'git/commits/[^ ]*' <<< "$*" | cut -d/ -f3)" ;;
  *'-X PATCH'*)
    exec 9> "$HUB/mutex"
    flock 9
    new=$(arg sha)
    [[ -f $HUB/ref && $(cat "$HUB/parents/$new") == "$(cat "$HUB/ref")" ]] || exit 1
    echo "$new" > "$HUB/ref"
    ;;
  *'-X DELETE'*) rm "$HUB/ref" ;;
  *'/git/refs -f'*) (set -o noclobber; arg sha > "$HUB/ref") 2> /dev/null || exit 1 ;;
  *git/ref/*) cat "$HUB/ref" 2> /dev/null ;;
  *) echo "gh: not expected: $*" >&2; exit 1 ;;
esac
GH
printf '#!/bin/sh\nexec /usr/bin/env -i /bin/sleep 0.05\n' > "$work/bin/sleep"
sed -i 's/command sleep/\/bin\/sleep/' "$work/bin/gh"
chmod +x "$work/bin"/*

gpg --batch --quiet --passphrase '' --quick-gen-key release ed25519 sign 2> /dev/null
RELEASE_GPG_KEY=$(gpg --batch --armor --export-secret-keys release)
export RELEASE_GPG_KEY

expect() {
  if [[ $2 == "$3" ]]; then echo "pass $1"; else echo "FAIL $1: $3, not $2"; sed 's/^/  /' "$HUB"/log "$work"/out.*; fail=1; fi
}
publish() { # version
  echo "the app, $1" > "$work/$1.zip"
  VERSION=$1 "$manifest" repo "$work/$1.zip" "$1" "https://example.invalid/$1.zip" "$name" --fixed > "$work/out.$1" 2>&1
}
reset() {
  rm -rf "$HUB"
  mkdir -p "$HUB"/{assets,commits,parents}
  rm -f "$work"/out.*
  : > "$HUB/log"
}
served() {
  gpg --batch --verify "$HUB/assets/$name.json.sig" "$HUB/assets/$name.json" 2> /dev/null && echo -n "signed "
  echo "$(jq -r .version "$HUB/assets/$name.json") $(sed 's/.*, //' "$HUB/assets/$name.zip")" \
    "$([[ $(jq -r .sha256 "$HUB/assets/$name.json") == "$(sha256sum < "$HUB/assets/$name.zip" | cut -d' ' -f1)" ]] && echo same)"
}
together() { # version version: published at once, the second one uploads slowly
  local a b
  publish "$1" & a=$!
  SLOW=1 publish "$2" & b=$!
  wait "$a"; a=$?
  wait "$b"; echo "$a $?"
}

for round in 1 2 3; do
  for pair in "2026.12.43 2026.12.9" "2026.12.9 2026.12.43"; do
    reset
    publish 2026.12.8
    rm -f "$HUB"/read.*
    # shellcheck disable=SC2086
    codes=$(together $pair)
    expect "round $round, $pair at once: the newer one is served whole" "0 0 signed 2026.12.43 2026.12.43 same" "$codes $(served)"
    expect "round $round, the lock is given back" no "$([[ -f $HUB/ref ]] && echo yes || echo no)"
  done
done

# A run that was cancelled an hour ago holds the lock, and two runs wait for it.
reset
publish 2026.12.8
rm -f "$HUB"/read.*
echo dead > "$HUB/ref"
date -u -d '1 hour ago' +%FT%TZ > "$HUB/commits/dead"
expect "a dead run's lock goes to one of two" "0 0 signed 2026.12.43 2026.12.43 same" "$(together 2026.12.43 2026.12.9) $(served)"

# A lock in use is waited for.
reset
echo live > "$HUB/ref"
date -u +%FT%TZ > "$HUB/commits/live"
publish 2026.12.43 &
/bin/sleep 0.6
expect "nothing is uploaded while another run holds the lock" "" "$(ls "$HUB/assets")"
rm "$HUB/ref"
wait
expect "and it goes on afterwards" "signed 2026.12.43 2026.12.43 same" "$(served)"
exit "$fail"
