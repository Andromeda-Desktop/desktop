#!/usr/bin/env bash
# Exercise the installer in disposable /etc fixtures and use real signatures for
# the exact interpreter entry point embedded by the Settings helper. No network or sudo.
set -euo pipefail
root=$(cd "$(dirname "$0")/../.." && pwd)
work=$(mktemp -d)
trap 'rm -rf -- "$work"' EXIT
mkdir -m 700 "$work/keys" "$work/bin" "$work/etc" "$work/assets"
export FIXTURE="$work"
export GNUPGHOME="$work/keys"
if [[ $# == 1 ]]; then
  # A sandbox without Unix sockets cannot start gpg-agent to create a test key.
  # It may supply previously signed fixture files; verification still uses real GPG.
  cp "$1"/{andromeda-release.asc,andromeda.db,andromeda.db.sig,InRelease,Packages.gz} "$work/assets/"
  fingerprint=$(gpg --batch --show-keys --with-colons "$work/assets/andromeda-release.asc" | awk -F: '$1=="fpr"{print $10; exit}')
else
  gpg --quiet --batch --pinentry-mode loopback --passphrase '' --quick-generate-key 'Stable index test' ed25519 sign 1d
  fingerprint=$(gpg --batch --with-colons --list-keys | awk -F: '$1=="fpr"{print $10; exit}')
  gpg --armor --export "$fingerprint" > "$work/assets/andromeda-release.asc"
  echo catalogue | gzip -c > "$work/assets/Packages.gz"
  sum=$(sha256sum "$work/assets/Packages.gz")
  printf 'SHA256:\n %s %s Packages.gz\n' "${sum%% *}" "$(wc -c < "$work/assets/Packages.gz")" > "$work/Release"
  gpg --batch --clearsign -o "$work/assets/InRelease" "$work/Release"
  printf 'fixture catalog' > "$work/assets/andromeda.db"
  gpg --batch --detach-sign "$work/assets/andromeda.db"
fi
real_path=$PATH
cat > "$work/bin/curl" <<'MOCK'
#!/usr/bin/env bash
set -eu
while (($#)); do
  case $1 in https://*) url=$1;; -o) shift; out=$1;; esac
  shift
done
echo "$url" >> "$FIXTURE/requests"
cp "$FIXTURE/assets/${url##*/}" "$out"
MOCK
chmod +x "$work/bin/curl"
# Only substitute the throwaway public fingerprint and test root in the fixture
# copy. The production verifier is never allowed to override its pinned key.
sed -e "s/^KEY=.*/KEY=$fingerprint/" -e "s|/etc/|$work/etc/|g" "$root/install.sh" > "$work/installer"
export PATH="$work/bin:$real_path"
probe() {
  /usr/bin/bash --noprofile --norc -c "$(cat "$work/installer")" andromeda-install \
    --check-stable-index "$1" "$2" "$work/assets/andromeda-release.asc"
}
source "$work/installer"
pass() { printf 'PASS: %s\n' "$1"; }
refused() { if "$@"; then echo "unexpected success: $*" >&2; exit 1; fi; }
mkdir -p "$work/etc/apt/sources.list.d"
as_root() {
  case $1 in
    install|tee) "$@";;
    pacman-key|debconf-set-selections) :;;
    *) echo "unexpected privileged command $*" >&2; exit 2;;
  esac
}
apt_refresh() { :; }
pacman-conf() { printf '%s\n' core; }
apt-cache() { printf '  Candidate: 1.0\n'; }
channel=stable
printf 'ID=arch\n' > "$work/etc/os-release"
configure_repository
grep -Fxq "Server = $STABLE_REPO" "$work/etc/pacman.conf"
rm "$work/etc/pacman.conf"
file=$work/etc/apt/sources.list.d/andromeda.list
for variant in ubuntu debian; do
  if [[ $variant == ubuntu ]]; then
    printf 'ID=ubuntu\nUBUNTU_CODENAME=resolute\n' > "$work/etc/os-release"
    want=$STABLE_REPO
  else
    printf 'ID=debian\n' > "$work/etc/os-release"
    want=$DEBIAN_STABLE_REPO
  fi
  configure_repository
  grep -Fq "] $want ./" "$file"
  rm "$file"
done
rm -r "$work/etc/apt/keyrings"
pass 'fresh explicit Stable persists the verified Arch, Ubuntu and Debian source'
probe arch "$STABLE_REPO"
probe apt "$STABLE_REPO"
probe apt "$DEBIAN_STABLE_REPO"
pass 'signed Arch, Ubuntu and Debian indexes accepted'
refused probe apt "https://example.invalid/custom"
refused /usr/bin/bash -c "$(cat "$root/install.sh")" andromeda-install \
    --check-stable-index arch "$STABLE_REPO" "$work/assets/andromeda-release.asc"
pass 'custom endpoint and wrong signer rejected'
echo tamper >> "$work/assets/andromeda.db"
refused probe arch "$STABLE_REPO"
echo tamper >> "$work/assets/Packages.gz"
refused probe apt "$STABLE_REPO"
pass 'tampered Arch database and mismatched apt package index rejected'
rm "$work/assets/InRelease" "$work/assets/andromeda.db.sig"
printf 'ID=debian\n' > "$work/etc/os-release"
channel=stable
refused configure_repository
[[ ! -e $work/etc/apt/sources.list.d/andromeda.list && ! -e $work/etc/apt/keyrings ]]
grep -Fxq "$DEBIAN_STABLE_REPO/InRelease" "$work/requests"
printf 'ID=arch\n' > "$work/etc/os-release"
refused configure_repository
[[ ! -e $work/etc/pacman.conf ]]
pass 'fresh unavailable Stable leaves both source and key configuration untouched'
printf 'ID=ubuntu\nUBUNTU_CODENAME=resolute\n' > "$work/etc/os-release"
channel=
configure_repository
file=$work/etc/apt/sources.list.d/andromeda.list
grep -Fq "$EARLY_REPO" "$file"
echo 'deb https://example.invalid/mirror ./' > "$file"
: > "$work/requests"
channel=stable
configure_repository
grep -Fxq 'deb https://example.invalid/mirror ./' "$file"
! grep -q '/stable/' "$work/requests" || exit 1
pass 'Early still installs and explicit Stable rerun preserves existing custom source without probing'
