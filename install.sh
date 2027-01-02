#!/usr/bin/env bash
# Installs Andromeda on Arch Linux, Ubuntu 26.04, Debian testing/sid or Kali:
#   curl -fsSL https://github.com/Andromeda-Desktop/desktop/releases/latest/download/install.sh | bash
set -euo pipefail
EARLY_REPO=https://github.com/Andromeda-Desktop/desktop/releases/latest/download
STABLE_REPO=https://github.com/Andromeda-Desktop/desktop/releases/download/stable
DEBIAN_EARLY_REPO=https://github.com/Andromeda-Desktop/desktop/releases/download/debian
DEBIAN_STABLE_REPO=https://github.com/Andromeda-Desktop/desktop/releases/download/stable-debian
channel=
# The release signing key; pacman and apt accept only packages it signed.
KEY=97DD7B3B28BE58AC8787E32D11437B48C42663B5

as_root() { if ((EUID == 0)); then "$@"; else sudo "$@"; fi; }

# Downloads the release key into a file of its own, which must hold that key and no other, and prints the file's name.
fetch_key() {
  local file
  file=$(mktemp)
  curl -fsSL "$EARLY_REPO/andromeda-release.asc" -o "$file"
  [[ $(gpg --show-keys --with-colons "$file" | awk -F: '/^pub/ { key = 1 } /^fpr/ && key { print $10; key = 0 }') == "$KEY" ]] \
    || { echo "The downloaded key is not the Andromeda release key." >&2; exit 1; }
  echo "$file"
}

# Read-only preflight, also used by the Settings helper. Only the fixed release
# endpoints are selectable; the package manager still verifies every real update.
check_stable_index() (
  local format=$1 repo=$2 key=$3 work expected actual
  case "$format:$repo" in
    "arch:$STABLE_REPO" | "apt:$STABLE_REPO" | "apt:$DEBIAN_STABLE_REPO") ;;
    *) echo "Unknown Stable repository." >&2; return 1 ;;
  esac
  work=$(mktemp -d) || return 1
  trap 'rm -rf -- "$work"' EXIT
  local -a verifier=(gpg --no-options --homedir "$work" --batch --no-autostart --no-auto-key-retrieve --disable-dirmngr)
  "${verifier[@]}" --output "$work/signer.gpg" --dearmor "$key" || return 1
  verifier+=(--no-default-keyring --keyring "$work/signer.gpg")
  get_index() {
    curl -q --proto '=https' --proto-redir '=https' --connect-timeout 4 --max-time 8 \
      --max-filesize "$2" -fsSL "$repo/$1" -o "$work/$1"
  }
  if [[ $format == arch ]]; then
    get_index andromeda.db.sig 16384 && get_index andromeda.db 134217728 || return 1
    "${verifier[@]}" --assert-signer "$KEY" --verify "$work/andromeda.db.sig" "$work/andromeda.db"
  else
    get_index InRelease 1048576 || return 1
    "${verifier[@]}" --assert-signer "$KEY" --output "$work/Release" --decrypt "$work/InRelease" || return 1
    expected=$(awk '/^[^ ]/{sha=($0=="SHA256:")} sha && $3=="Packages.gz"{print $1}' "$work/Release") || return 1
    [[ $expected =~ ^[[:xdigit:]]{64}$ ]] || return 1
    get_index Packages.gz 134217728 || return 1
    actual=$(sha256sum "$work/Packages.gz") || return 1
    [[ ${actual%% *} == "$expected" ]]
  fi
)

require_stable_index() {
  check_stable_index "$@" || {
    echo "Cannot verify the Stable package index; the Andromeda source was not changed." >&2
    return 1
  }
}

apt_refresh() { as_root apt-get -o Acquire::Retries=5 -o APT::Update::Error-Mode=any update; }

# One owner changes the source of a computer that has one: andromeda-update-helper.
keep_source() {
  [[ -z $channel ]] || echo "This computer already has an Andromeda update source; choose Early or Stable in Settings, Software update." >&2
}

apt_repository() {
  local key_file file=/etc/apt/sources.list.d/andromeda.list fresh=0
  if [[ ! -e $file && ! -L $file ]]; then fresh=1; fi
  command -v gpg > /dev/null || { apt_refresh && as_root apt-get install -y gnupg; }
  key_file=$(fetch_key)
  if [[ $channel == stable && $fresh == 1 ]]; then
    require_stable_index apt "$1" "$key_file" || { rm -f "$key_file"; return 1; }
  fi
  if [[ ${2:-} == debian ]]; then enable_contrib; fi
  as_root install -d -m 755 /etc/apt/keyrings
  as_root install -m 644 "$key_file" /etc/apt/keyrings/andromeda.asc
  rm -f "$key_file"
  if [[ $fresh == 1 && ! -e $file && ! -L $file ]]; then
    echo "deb [signed-by=/etc/apt/keyrings/andromeda.asc] $1 ./" | as_root tee "$file" > /dev/null
  else
    keep_source
  fi
  apt_refresh
  # Link needs scrcpy's server binary, which scrcpy's package downloads only when this question is answered yes.
  echo 'scrcpy scrcpy/update_server boolean true' | as_root debconf-set-selections
}

enable_contrib() {
  # scrcpy is in Debian's contrib component, which a default Debian install does not enable.
  apt_refresh
  if ! apt-cache policy scrcpy | grep 'Candidate: [0-9]' > /dev/null; then
    if [[ -f /etc/apt/sources.list.d/debian.sources ]]; then
      as_root sed -i '/^Components:/{/contrib/!s/$/ contrib/}' /etc/apt/sources.list.d/debian.sources
    else
      as_root sed -i -E '/^deb(-src)? /{/ contrib/!s/ main( |$)/ main contrib\1/}' /etc/apt/sources.list
    fi
  fi
}

configure_repository() {
  [[ $(uname -m) == x86_64 ]] || { echo "Andromeda needs an x86_64 PC." >&2; exit 1; }
  # shellcheck source=/dev/null
  . /etc/os-release
  local key_file repositories repo=$EARLY_REPO debian_repo=$DEBIAN_EARLY_REPO
  if [[ $channel == stable ]]; then repo=$STABLE_REPO debian_repo=$DEBIAN_STABLE_REPO; fi
  case $ID in
  arch | cachyos | endeavouros | manjaro)
    repositories=$(pacman-conf --repo-list)
    key_file=$(fetch_key)
    if [[ $channel == stable ]] && ! grep -Fxq andromeda <<< "$repositories"; then
      require_stable_index arch "$repo" "$key_file" || { rm -f "$key_file"; return 1; }
    fi
    as_root pacman-key --add "$key_file"
    rm -f "$key_file"
    as_root pacman-key --lsign-key "$KEY"
    local current_repositories
    current_repositories=$(pacman-conf --repo-list)
    if ! grep -Fxq andromeda <<< "$repositories" && ! grep -Fxq andromeda <<< "$current_repositories"; then
      # Arch's default takes a package list without a signature.
      printf '\n[andromeda]\nSigLevel = Required\nServer = %s\n' "$repo" | as_root tee -a /etc/pacman.conf > /dev/null
    else
      keep_source
    fi
    ;;
  ubuntu | linuxmint | pop)
    # Mint and Pop!_OS name the Ubuntu they are built on, and take its packages.
    [[ ${UBUNTU_CODENAME:-} == resolute ]] \
      || { echo "Andromeda needs Ubuntu 26.04, or a Linux Mint or Pop!_OS built on it (this is ${PRETTY_NAME:-$ID $VERSION_ID})." >&2; exit 1; }
    apt_repository "$repo"
    ;;
  debian | kali)
    # Debian testing and sid have no VERSION_ID; Debian 13 lacks libglycin-2.
    [[ $ID == kali || -z ${VERSION_ID:-} ]] || { echo "Andromeda needs Debian testing or sid (this is Debian $VERSION_ID)." >&2; exit 1; }
    apt_repository "$debian_repo" debian
    ;;
  *)
    echo "Andromeda supports Arch Linux, Ubuntu 26.04, Linux Mint 27, Pop!_OS 26.04, Debian testing/sid and Kali (this is ${PRETTY_NAME:-$ID})." >&2
    exit 1
    ;;
  esac
}

if [[ ${BASH_SOURCE[0]:-$0} == "$0" ]]; then
  # The helper embeds this exact installer (never downloads executable code).
  # This mode does not install, invoke sudo or write package-manager state.
  if [[ $# == 4 && $1 == --check-stable-index ]]; then
    require_stable_index "$2" "$3" "$4"
    exit
  fi
  case $#:$* in
    0:) ;;
    1:--early) channel=early ;;
    1:--stable) channel=stable ;;
    *) echo 'Usage: install.sh [--early | --stable]' >&2; exit 2 ;;
  esac
  configure_repository
  # Under curl | bash the package manager needs its own input for questions.
  case $ID in
    arch | cachyos | endeavouros | manjaro) as_root pacman -Syu andromeda < /dev/tty ;;
    *) as_root apt-get install -y andromeda < /dev/tty ;;
  esac
  echo "Andromeda is installed. Log out and choose Andromeda on the login screen."
fi
