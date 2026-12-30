#!/usr/bin/env bash
# Installs Andromeda from the latest GitHub release on Arch Linux, Ubuntu 26.04, Debian testing/sid or Kali:
#   curl -fsSL https://github.com/Andromeda-Desktop/desktop/releases/latest/download/install.sh | bash
set -euo pipefail
REPO=https://github.com/Andromeda-Desktop/desktop/releases/latest/download
# The release signing key; pacman and apt accept only packages it signed.
KEY=97DD7B3B28BE58AC8787E32D11437B48C42663B5

[[ $(uname -m) == x86_64 ]] || { echo "Andromeda needs an x86_64 PC." >&2; exit 1; }
# shellcheck source=/dev/null
. /etc/os-release

# Downloads the release key into a file of its own, which must hold that key and no other, and prints the file's name.
fetch_key() {
  local file
  file=$(mktemp)
  curl -fsSL "$REPO/andromeda-release.asc" -o "$file"
  [[ $(gpg --show-keys --with-colons "$file" | awk -F: '/^pub/ { key = 1 } /^fpr/ && key { print $10; key = 0 }') == "$KEY" ]] \
    || { echo "The downloaded key is not the Andromeda release key." >&2; exit 1; }
  echo "$file"
}

# Adds the signed apt repository at $1 and installs Andromeda from it.
apt_install() {
  command -v gpg > /dev/null || { sudo apt-get update && sudo apt-get install -y gnupg; }
  sudo install -d -m 755 /etc/apt/keyrings
  key_file=$(fetch_key)
  sudo install -m 644 "$key_file" /etc/apt/keyrings/andromeda.asc
  rm -f "$key_file"
  echo "deb [signed-by=/etc/apt/keyrings/andromeda.asc] $1 ./" | sudo tee /etc/apt/sources.list.d/andromeda.list > /dev/null
  sudo apt-get update
  # Link needs scrcpy's server binary, which scrcpy's package downloads only when this question is answered yes.
  echo 'scrcpy scrcpy/update_server boolean true' | sudo debconf-set-selections
  # Under curl | bash, stdin is the script: debconf must read answers to its questions from the terminal.
  sudo apt-get install -y andromeda < /dev/tty
}

# Adds the signed RPM repository at $1 and installs Andromeda using $2 (dnf or zypper).
rpm_install() {
  local baseurl=$1 mgr=$2 key_file
  if [[ -z $baseurl ]]; then
    echo "The RPM repository for ${PRETTY_NAME:-$ID} is not published yet." >&2
    exit 1
  fi
  key_file=$(fetch_key)
  sudo install -D -m 644 "$key_file" /etc/pki/rpm-gpg/RPM-GPG-KEY-andromeda
  sudo rpm --import "$key_file"
  rm -f "$key_file"
  if [[ $mgr == dnf ]]; then
    sudo tee /etc/yum.repos.d/andromeda.repo > /dev/null <<EOF
[andromeda]
name=Andromeda
baseurl=$baseurl
enabled=1
gpgcheck=1
repo_gpgcheck=1
gpgkey=file:///etc/pki/rpm-gpg/RPM-GPG-KEY-andromeda
EOF
    sudo dnf install -y andromeda < /dev/tty
    echo "Note: Fedora ships no scrcpy package, and ffmpeg-free omits H.264, HEVC and AAC codecs."
  else
    sudo tee /etc/zypp/repos.d/andromeda.repo > /dev/null <<EOF
[andromeda]
name=Andromeda
baseurl=$baseurl
enabled=1
autorefresh=1
gpgcheck=1
repo_gpgcheck=1
gpgkey=file:///etc/pki/rpm-gpg/RPM-GPG-KEY-andromeda
EOF
    sudo zypper --non-interactive refresh andromeda
    sudo zypper install andromeda < /dev/tty
  fi
}

case $ID in
  arch | cachyos | endeavouros | manjaro)
    key_file=$(fetch_key)
    sudo pacman-key --add "$key_file"
    rm -f "$key_file"
    sudo pacman-key --lsign-key "$KEY"
    if ! grep -q '^\[andromeda\]' /etc/pacman.conf; then
      # Arch's default takes a package list without a signature.
      printf '\n[andromeda]\nSigLevel = Required\nServer = %s\n' "$REPO" | sudo tee -a /etc/pacman.conf > /dev/null
    fi
    # Under curl | bash, stdin is the script: pacman must read its questions (replace a conflicting package) from the terminal.
    sudo pacman -Syu andromeda < /dev/tty
    ;;
  ubuntu)
    [[ $VERSION_ID == 26.04 ]] || { echo "Andromeda needs Ubuntu 26.04 (this is $VERSION_ID)." >&2; exit 1; }
    apt_install "$REPO"
    ;;
  debian | kali)
    # Debian testing and sid have no VERSION_ID; Debian 13 lacks libglycin-2.
    [[ $ID == kali || -z ${VERSION_ID:-} ]] || { echo "Andromeda needs Debian testing or sid (this is Debian $VERSION_ID)." >&2; exit 1; }
    # scrcpy is in Debian's contrib component, which a default Debian install does not enable.
    sudo apt-get update
    if ! apt-cache policy scrcpy | grep 'Candidate: [0-9]' > /dev/null; then
      if [[ -f /etc/apt/sources.list.d/debian.sources ]]; then
        sudo sed -i '/^Components:/{/contrib/!s/$/ contrib/}' /etc/apt/sources.list.d/debian.sources
      else
        sudo sed -i -E '/^deb(-src)? /{/ contrib/!s/ main( |$)/ main contrib\1/}' /etc/apt/sources.list
      fi
    fi
    apt_install https://github.com/Andromeda-Desktop/desktop/releases/download/debian
    ;;
  fedora)
    [[ $VERSION_ID == 45 ]] || { echo "Andromeda needs Fedora 45 (this is Fedora $VERSION_ID)." >&2; exit 1; }
    rpm_install "${ANDROMEDA_RPM_REPO:-}" dnf
    ;;
  opensuse-tumbleweed)
    rpm_install "${ANDROMEDA_RPM_REPO:-}" zypper
    ;;
  *)
    echo "Andromeda supports Arch Linux, Ubuntu 26.04, Debian testing/sid, Kali, Fedora 45 and openSUSE Tumbleweed (this is ${PRETTY_NAME:-$ID})." >&2
    exit 1
    ;;
esac

echo "Andromeda is installed. Log out and choose Andromeda on the login screen."
