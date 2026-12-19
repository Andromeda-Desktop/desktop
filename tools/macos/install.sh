#!/bin/sh
# Installs or updates Andromeda apps for macOS, each from its newest release:
#   curl -fsSL https://raw.githubusercontent.com/Andromeda-Desktop/desktop/main/tools/macos/install.sh | sh -s player link
# APPS: terminal, player, link; APP=VERSION pins one (player=2026.12.17, link=0.2.36).
# curl sets no quarantine flag, so Gatekeeper does not block the unnotarized apps.
set -eu

main() {
  [ $# -gt 0 ] || fail "name the apps to install: terminal, player, link (sh -s player link)"
  [ "$(uname -s)" = Darwin ] || fail "this installer is for macOS"
  [ "$(uname -m)" = arm64 ] || fail "Andromeda apps need an Apple silicon Mac"
  major=$(sw_vers -productVersion | cut -d. -f1)
  [ "$major" -ge 26 ] || fail "Andromeda apps need macOS 26 or later (this Mac has $(sw_vers -productVersion))"
  for spec in "$@"; do
    url "$spec" > /dev/null
  done

  tmp=$(mktemp -d)
  trap 'rm -rf "$tmp"' EXIT
  dest=/Applications
  [ -w "$dest" ] || { dest=$HOME/Applications; mkdir -p "$dest"; }
  for spec in "$@"; do
    install_app "$spec"
  done
}

# The download of APP[=VERSION]; without a version, the Latest release's fixed name.
url() {
  app=${1%%=*}
  version=
  case $1 in *=*) version=${1#*=} ;; esac
  desktop=https://github.com/Andromeda-Desktop/desktop/releases
  case $app in
    terminal | player)
      name=$(title "$app")
      if [ -n "$version" ]; then
        echo "$desktop/download/$app-v$version/Andromeda-$name-$version-macos-arm64.zip"
      else
        echo "$desktop/latest/download/Andromeda-$name-macos-arm64.zip"
      fi
      ;;
    link)
      if [ -n "$version" ]; then
        echo "https://github.com/Andromeda-Desktop/link/releases/download/v$version/Andromeda-Link-macos-arm64.zip"
      else
        echo "https://github.com/Andromeda-Desktop/link/releases/latest/download/Andromeda-Link-macos-arm64.zip"
      fi
      ;;
    *) fail "unknown app '$app': choose terminal, player or link" ;;
  esac
}

title() {
  case $1 in
    terminal) echo Terminal ;;
    player) echo Player ;;
    link) echo Link ;;
  esac
}

# Link's app loads its background agents itself on first open, so every app opens once installed.
install_app() {
  bundle="Andromeda $(title "${1%%=*}").app"
  src=$(url "$1")
  rm -rf "$tmp/unpack"
  mkdir "$tmp/unpack"
  echo "Downloading $src"
  curl -fL --progress-bar -o "$tmp/app.zip" "$src"
  ditto -x -k "$tmp/app.zip" "$tmp/unpack"
  [ -d "$tmp/unpack/$bundle" ] || fail "the download holds no $bundle"
  osascript -e "quit app \"${bundle%.app}\"" 2> /dev/null || true
  rm -rf "${dest:?}/$bundle"
  ditto "$tmp/unpack/$bundle" "$dest/$bundle"
  echo "Installed $dest/$bundle"
  open "$dest/$bundle"
}

fail() {
  echo "install: $*" >&2
  exit 1
}

main "$@"
