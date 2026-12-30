#!/usr/bin/env bash
# Installs Andromeda from the latest GitHub release on Arch Linux, Ubuntu 26.04, Debian testing/sid or Kali:
#   curl -fsSL https://github.com/Andromeda-Desktop/desktop/releases/latest/download/install.sh | bash
set -euo pipefail
REPO=https://github.com/Andromeda-Desktop/desktop/releases/latest/download
# The release signing key; pacman and apt accept only packages it signed.
KEY=97DD7B3B28BE58AC8787E32D11437B48C42663B5

as_root() { if ((EUID == 0)); then "$@"; else sudo "$@"; fi; }

# Downloads the release key into a file of its own, which must hold that key and no other, and prints the file's name.
fetch_key() {
  local file
  file=$(mktemp)
  curl -fsSL "$REPO/andromeda-release.asc" -o "$file"
  [[ $(gpg --show-keys --with-colons "$file" | awk -F: '/^pub/ { key = 1 } /^fpr/ && key { print $10; key = 0 }') == "$KEY" ]] \
    || { echo "The downloaded key is not the Andromeda release key." >&2; exit 1; }
  echo "$file"
}

apt_refresh() { as_root apt-get -o Acquire::Retries=5 -o APT::Update::Error-Mode=any update; }

apt_repository() {
  command -v gpg > /dev/null || { apt_refresh && as_root apt-get install -y gnupg; }
  as_root install -d -m 755 /etc/apt/keyrings
  local key_file
  key_file=$(fetch_key)
  as_root install -m 644 "$key_file" /etc/apt/keyrings/andromeda.asc
  rm -f "$key_file"
  echo "deb [signed-by=/etc/apt/keyrings/andromeda.asc] $1 ./" | as_root tee /etc/apt/sources.list.d/andromeda.list > /dev/null
  apt_refresh
  # Link needs scrcpy's server binary, which scrcpy's package downloads only when this question is answered yes.
  echo 'scrcpy scrcpy/update_server boolean true' | as_root debconf-set-selections
}

configure_repository() {
  [[ $(uname -m) == x86_64 ]] || { echo "Andromeda needs an x86_64 PC." >&2; exit 1; }
  # shellcheck source=/dev/null
  . /etc/os-release
  local key_file
  case $ID in
  arch | cachyos | endeavouros | manjaro)
    key_file=$(fetch_key)
    as_root pacman-key --add "$key_file"
    rm -f "$key_file"
    as_root pacman-key --lsign-key "$KEY"
    if ! grep -q '^\[andromeda\]' /etc/pacman.conf; then
      # Arch's default takes a package list without a signature.
      printf '\n[andromeda]\nSigLevel = Required\nServer = %s\n' "$REPO" | as_root tee -a /etc/pacman.conf > /dev/null
    fi
    ;;
  ubuntu | linuxmint | pop)
    # Mint and Pop!_OS name the Ubuntu they are built on, and take its packages.
    [[ ${UBUNTU_CODENAME:-} == resolute ]] \
      || { echo "Andromeda needs Ubuntu 26.04, or a Linux Mint or Pop!_OS built on it (this is ${PRETTY_NAME:-$ID $VERSION_ID})." >&2; exit 1; }
    apt_repository "$REPO"
    ;;
  debian | kali)
    # Debian testing and sid have no VERSION_ID; Debian 13 lacks libglycin-2.
    [[ $ID == kali || -z ${VERSION_ID:-} ]] || { echo "Andromeda needs Debian testing or sid (this is Debian $VERSION_ID)." >&2; exit 1; }
    # scrcpy is in Debian's contrib component, which a default Debian install does not enable.
    apt_refresh
    if ! apt-cache policy scrcpy | grep 'Candidate: [0-9]' > /dev/null; then
      if [[ -f /etc/apt/sources.list.d/debian.sources ]]; then
        as_root sed -i '/^Components:/{/contrib/!s/$/ contrib/}' /etc/apt/sources.list.d/debian.sources
      else
        as_root sed -i -E '/^deb(-src)? /{/ contrib/!s/ main( |$)/ main contrib\1/}' /etc/apt/sources.list
      fi
    fi
    apt_repository https://github.com/Andromeda-Desktop/desktop/releases/download/debian
    ;;
  *)
    echo "Andromeda supports Arch Linux, Ubuntu 26.04, Linux Mint 27, Pop!_OS 26.04, Debian testing/sid and Kali (this is ${PRETTY_NAME:-$ID})." >&2
    exit 1
    ;;
  esac
}

if [[ ${BASH_SOURCE[0]:-$0} == "$0" ]]; then
  configure_repository
  # Under curl | bash the package manager needs its own input for questions.
  case $ID in
    arch | cachyos | endeavouros | manjaro) as_root pacman -Syu andromeda < /dev/tty ;;
    *) as_root apt-get install -y andromeda < /dev/tty ;;
  esac
  echo "Andromeda is installed. Log out and choose Andromeda on the login screen."
fi
