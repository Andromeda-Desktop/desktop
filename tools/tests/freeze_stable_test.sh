#!/usr/bin/env bash
set -euo pipefail
freeze=$(cd "$(dirname "$0")/.." && pwd)/freeze-stable.sh
work=$(mktemp -d)
trap 'gpgconf --kill all; rm -rf "$work"' EXIT
export STATE=$work GNUPGHOME=$work/key GITHUB_REPOSITORY=test/desktop
export PATH=$work/bin:$PATH
mkdir -m 700 "$GNUPGHOME"
mkdir -p "$work"/{bin,repo,debian,desc/pkg-1-1}

cat > "$work/bin/git" <<'SH'
#!/usr/bin/env bash
[[ $1 == ls-remote ]] || exit 1
if [[ $* == *-v20* ]]; then
  printf '%s refs/tags/%s\n' 1111111111111111111111111111111111111111 files-v2026.2.1 \
    4444444444444444444444444444444444444444 files-v2026.1.1 \
    "${VIEWER:-5555555555555555555555555555555555555555}" viewer-v2026.1.9
  exit
fi
printf '%s\n' '1111111111111111111111111111111111111111 refs/tags/v2^{}' \
  '2222222222222222222222222222222222222222 refs/tags/v2' \
  '3333333333333333333333333333333333333333 refs/tags/v1'
SH
cat > "$work/bin/gh" <<'SH'
#!/usr/bin/env bash
set -euo pipefail
case $1:$2 in
  api:repos/test/desktop/actions/runs/42) cat "$STATE/run.json"; exit ;;
  run:download)
    [[ $3 == 42 && $4 == -R && $5 == test/desktop && $6 == -n && $8 == -D ]]
    mkdir -p "$9"
    cp "$STATE/first/${7#frozen-}/"* "$9/"
    exit ;;
  api:repos/test/desktop/compare/*)
    case $2 in *1...5555*) echo behind ;; *1...6666*) echo ahead ;; *) exit 1 ;; esac
    exit ;;
  release:download) ;;
  *) exit 1 ;;
esac
release=$3
shift 3
patterns=()
while (($#)); do
  case $1 in
    -R) [[ $2 == test/desktop ]]; shift 2 ;;
    -D) dir=$2; shift 2 ;;
    -p) patterns+=("$2"); shift 2 ;;
    *) exit 1 ;;
  esac
done
printf '%s %s\n' "$release" "${patterns[*]}" >> "$STATE/requests"
for asset in "${patterns[@]}"; do cp "$STATE/$release/$asset" "$dir/"; done
if [[ $release == repo && ${patterns[0]} == *.deb && ${CHANGE:-} != '' ]]; then
  generation=$(cat "$STATE/generation")
  next=$((1 - generation))
  if [[ $CHANGE == always || $generation == 0 ]]; then
    cp "$STATE/generation-$next/"* "$STATE/debian/"
    echo "$next" > "$STATE/generation"
  fi
fi
SH
chmod +x "$work/bin/"*
gpg --batch --passphrase '' --quick-generate-key release ed25519 sign
gpg --batch --armor --export release > "$work/repo/andromeda-release.asc"
printf '#!/bin/sh\n' > "$work/repo/install.sh"

asset() {
  printf '%s\n' "$3" > "$work/$1/$2"
}
digest() { sha256sum "$1" | cut -d ' ' -f1; }
stanza() {
  local dir=$1 file=$2
  printf 'Package: pkg\nVersion: %s\nFilename: ./%s\nSHA256: %s\nSize: %s\n\n' \
    "$3" "$file" "$(digest "$dir/$file")" "${4:-$(stat -c %s "$dir/$file")}"
}
sign_apt() {
  printf 'SHA256:\n %s %s Packages\n' "$(digest "$1/Packages")" "$(stat -c %s "$1/Packages")" |
    gpg --batch --yes --clearsign -o "$1/InRelease"
}
run() { "$freeze" freeze "$work/$1" "$work/repo/andromeda-release.asc" > "$work/log" 2>&1; }
expect_failure() {
  if run "$1"; then echo "FAIL: $1" >&2; exit 1; fi
  if ! grep -q "$2" "$work/log"; then cat "$work/log" >&2; exit 1; fi
  [[ -z $(ls -A "$work/$1") ]]
  echo "pass $1"
}

asset repo pkg-1-1-any.pkg.tar.zst arch-package
arch=$work/repo/pkg-1-1-any.pkg.tar.zst
printf '%%NAME%%\npkg\n\n%%VERSION%%\n1-1\n\n%%FILENAME%%\n%s\n\n%%SHA256SUM%%\n%s\n\n%%CSIZE%%\n%s\n' \
  "${arch##*/}" "$(digest "$arch")" "$(stat -c %s "$arch")" > "$work/desc/pkg-1-1/desc"
tar -czf "$work/repo/andromeda.db.tar.gz" -C "$work/desc" pkg-1-1
cp "$work/repo/andromeda.db.tar.gz" "$work/repo/andromeda.files.tar.gz"
for index in "$work/repo/"*.tar.gz; do gpg --batch --detach-sign "$index"; done

asset repo pkg_20_all.deb ubuntu-old
asset repo pkg_2.1_all.deb ubuntu-new
asset repo unlisted.deb never-download-this
{ stanza "$work/repo" pkg_20_all.deb 20; stanza "$work/repo" pkg_2.1_all.deb 2:1; } > "$work/repo/Packages"
sign_apt "$work/repo"
for generation in 0 1; do
  dir=$work/generation-$generation
  mkdir "$dir"
  asset "generation-$generation" "pkg_${generation}_all.deb" "debian-$generation"
  stanza "$dir" "pkg_${generation}_all.deb" "$generation" > "$dir/Packages"
  sign_apt "$dir"
done
cp "$work/generation-0/"* "$work/debian/"
echo 0 > "$work/generation"

# A common build has a distinct app/core artifact on each distro, and the app's
# independent version need not match the core tag. Apps/core may supply identical files.
helper=$(dirname "$freeze")/stable-package-receipt.py
mkdir -p "$work/v2" "$work/artifacts/"{arch,core,deb-26.04,apt-26.04,deb-testing,apt-testing}
cp "$arch" "$work/artifacts/arch/"
cp "$arch" "$work/artifacts/core/"
for dir in deb-26.04 apt-26.04; do cp "$work/repo/pkg_2.1_all.deb" "$work/artifacts/$dir/pkg_2:1_all.deb"; done
for dir in deb-testing apt-testing; do cp "$work/generation-1/pkg_1_all.deb" "$work/artifacts/$dir/"; done
# An independently versioned application appears alongside the core in each signed Debian generation.
for generation in 0 1; do
  dir=$work/generation-$generation
  asset "generation-$generation" viewer_9.8_all.deb viewer-app
  stanza "$dir" viewer_9.8_all.deb 9.8 | sed 's/^Package: pkg$/Package: viewer/' >> "$dir/Packages"
  sign_apt "$dir"
done
cp "$work/generation-0/"* "$work/debian/"
cp "$work/generation-1/viewer_9.8_all.deb" "$work/artifacts/deb-testing/"
receipt=$work/v2/stable-packages-v1.json
python3 "$helper" create v2 1111111111111111111111111111111111111111 123 "$work/artifacts" > "$receipt"
gpg --batch --detach-sign "$receipt"
# Do not accept two different input files mapping to the same published asset name.
cp "$work/artifacts/apt-26.04/pkg_2:1_all.deb" "$work/artifacts/apt-26.04/pkg_2.1_all.deb"
printf 'conflict\n' >> "$work/artifacts/apt-26.04/pkg_2.1_all.deb"
if python3 "$helper" create v2 1111111111111111111111111111111111111111 123 "$work/artifacts" > /dev/null 2>"$work/log"; then
  echo 'FAIL: conflicting package copies' >&2; exit 1
fi
grep -q 'conflicting copies' "$work/log"
rm "$work/artifacts/apt-26.04/pkg_2.1_all.deb"
# Both reads can see a genuine and unchanged but older Debian index while the new
# core tag and the other two indexes are already live.
expect_failure static-stale-debian 'debian: signed index differs from exact build package set'
if ! CHANGE=once run first; then cat "$work/log" >&2; exit 1; fi
[[ $(grep -c 'early indexes or core tag changed' "$work/log") == 1 ]]
[[ $(head -n 3 "$work/requests" | cut -d ' ' -f1 | paste -sd,) == repo,repo,debian ]]
[[ -f $work/first/debian/pkg_1_all.deb && ! -e $work/first/debian/pkg_0_all.deb ]]
echo 'pass freeze reads all indexes first and retries all systems when one changes'
jq -e '.commit == "1111111111111111111111111111111111111111" and .tag == "v2" and
  (.packages | length == 1 and .[0].version == "2:1" and .[0].file == "pkg_2.1_all.deb" and (.[0].sha256 | length == 64))' \
  "$work/first/ubuntu/manifest.json" > /dev/null
if grep -qE 'pkg_20_all\.deb|unlisted\.deb' "$work/requests"; then exit 1; fi
cmp "$work/first/ubuntu/pkg_2.1_all.deb" "$work/repo/pkg_2.1_all.deb"
echo 'pass freeze downloads only indexed newest assets and records the peeled core commit'
cp "$receipt" "$receipt.good"
cp "$receipt.sig" "$receipt.good.sig"
jq '.commit="9999999999999999999999999999999999999999"' "$receipt.good" > "$receipt"
gpg --batch --yes --detach-sign "$receipt"
expect_failure wrong-source 'receipt is not for this release and source commit'
mv "$receipt.good" "$receipt"
mv "$receipt.good.sig" "$receipt.sig"
# Older versions of the same package may remain indexed (Ubuntu above). An extra
# distinct or missing package is not part of the build that Stable will certify.
asset debian obsolete_1_all.deb "obsolete"
stanza "$work/debian" obsolete_1_all.deb 1 | sed 's/^Package: pkg$/Package: obsolete/' >> "$work/debian/Packages"
sign_apt "$work/debian"
expect_failure extra-package 'debian: signed index differs from exact build package set'
stanza "$work/debian" pkg_1_all.deb 1 > "$work/debian/Packages"
sign_apt "$work/debian"
expect_failure missing-app 'debian: signed index differs from exact build package set'
cp "$work/generation-1/"* "$work/debian/"
VIEWER=6666666666666666666666666666666666666666 expect_failure unit-released-later 'no complete test covers it: viewer-v2026.1.9 '
CHANGE=always expect_failure changing-index 'could not freeze all three'
[[ $(grep -c 'early indexes or core tag changed' "$work/log") == 3 ]]

# A valid index may also point at a rebuild with exactly the same filename/version.
asset debian viewer_9.8_all.deb other-build
{ stanza "$work/debian" pkg_1_all.deb 1; stanza "$work/debian" viewer_9.8_all.deb 9.8 | sed 's/^Package: pkg$/Package: viewer/'; } > "$work/debian/Packages"
sign_apt "$work/debian"
expect_failure replaced-unit 'debian: signed index differs from exact build package set'
cp "$work/generation-1/"* "$work/debian/"
mv "$receipt.sig" "$receipt.sig.saved"
expect_failure no-receipt 'no package receipt'
mv "$receipt.sig.saved" "$receipt.sig"
cp "$receipt" "$receipt.saved"
printf '\n' >> "$receipt"
expect_failure invalid-receipt 'missing or invalid signed package receipt'
mv "$receipt.saved" "$receipt"

asset repo pkg_2.1_all.deb ubuntu-bad
expect_failure wrong-package-sha 'differs from the signed index'
asset repo pkg_2.1_all.deb ubuntu-new
stanza "$work/repo" pkg_2.1_all.deb 2:1 999 > "$work/repo/Packages"
sign_apt "$work/repo"
expect_failure wrong-package-size 'differs from the signed index'
stanza "$work/repo" pkg_2.1_all.deb 2:1 > "$work/repo/Packages"
expect_failure unsigned-apt-index 'could not freeze all three'
sign_apt "$work/repo"
printf 'tampered\n' >> "$work/repo/andromeda.files.tar.gz"
expect_failure unsigned-arch-files-index 'could not freeze all three'

jq -n '{event:"workflow_dispatch", path:".github/workflows/promote-stable.yml", repository:{full_name:"test/desktop"},
  head_repository:{full_name:"test/desktop"}, head_branch:"main", status:"completed", conclusion:"success"}' > "$work/good.json"
cp "$work/good.json" "$work/run.json"
"$freeze" restore 42 "$work/restored" "$work/repo/andromeda-release.asc"
diff -qr "$work/first" "$work/restored"
echo 'pass rollback takes the passed promotion’s three frozen artifacts'
mv "$work/first/debian/stable-packages-v1.json" "$work/old-receipt.json"
if "$freeze" restore 42 "$work/legacy" "$work/repo/andromeda-release.asc" > "$work/log" 2>&1; then
  echo 'FAIL: unsigned legacy rollback' >&2; exit 1
fi
grep -q 'missing or invalid signed package receipt' "$work/log"
[[ ! -e "$work/legacy" ]]
mv "$work/old-receipt.json" "$work/first/debian/stable-packages-v1.json"
echo 'pass rollback refuses a snapshot without the original build receipt'
for change in '.path = ".github/workflows/e2e.yml"' '.head_repository.full_name = "fork/desktop"' \
              '.repository.full_name = "other/desktop"' '.head_branch = "topic"' '.conclusion = "failure"'; do
  jq "$change" "$work/good.json" > "$work/run.json"
  if "$freeze" restore 42 "$work/refused" "$work/repo/andromeda-release.asc" > "$work/log" 2>&1; then echo "FAIL: rollback accepts $change" >&2; exit 1; fi
  grep -q 'from_run must be a passed promote-stable.yml run' "$work/log"
  [[ ! -e $work/refused ]]
done
echo 'pass rollback refuses another workflow, repository, branch, or failed run'
