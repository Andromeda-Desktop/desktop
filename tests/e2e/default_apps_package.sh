#!/usr/bin/env bash
# P7 (docs/apps.md): in an Andromeda session with a clean HOME, the package's own apps are the defaults:
# Files for folders, Photos (in the Files build) for images, Viewer for PDFs, Player for audio and video, Text Editor for text, App Store for downloaded apps.
# Installs the five apps from the root build
# (no rebuild) and session/applications/andromeda-mimeapps.list into a staging prefix, as pkg/PKGBUILD does.
# Fails when `xdg-mime query default` gives another app for a type, or when a default names a .desktop file that
# is not installed. A session that is not Andromeda (XDG_CURRENT_DESKTOP=GNOME) must keep its own defaults.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
STAGE=$(mktemp -d)
trap 'rm -rf "$STAGE"' EXIT
fail() { echo "FAIL: $*"; exit 1; }

[[ -f $ROOT/build/meson-private/install.dat ]] || { echo "SKIP: build is not set up"; exit 77; }
skip=$(meson introspect --projectinfo "$ROOT/build" | python3 -c '
import json, sys
names = {s["name"] for s in json.load(sys.stdin)["subprojects"]}
apps = set(sys.argv[1:])
if apps - names:
    print("SKIP: build is missing " + ", ".join(sorted(apps - names)), file=sys.stderr)
    sys.exit(77)
print(",".join(sorted(names - apps)))
' files viewer player editor store)
meson install -C "$ROOT/build" --destdir "$STAGE" --skip-subprojects "$skip" --no-rebuild --quiet > /dev/null
APPS=$(find "$STAGE" -type d -path '*/share/applications' | head -n 1)
[[ -n $APPS ]] || fail "no applications dir was installed"
install -Dm644 "$ROOT/session/applications/andromeda-mimeapps.list" "$APPS/andromeda-mimeapps.list"
# A distro-wide plain list names another folder app (Exec must resolve to a file: xdg-mime drops builtins): Andromeda's list must win over it only in an Andromeda session.
printf '[Desktop Entry]\nType=Application\nName=Other\nExec=env\nMimeType=inode/directory;\n' > "$APPS/other-files.desktop"
printf '[Default Applications]\ninode/directory=other-files.desktop\n' > "$APPS/mimeapps.list"
# A browser nobody chose as the default yet, last by name.
printf '[Desktop Entry]\nType=Application\nName=Browser\nExec=env\nMimeType=text/html;\n' > "$APPS/zz-browser.desktop"
mkdir -p "$STAGE/home"

# xdg-mime skips a default whose Exec binary is not on PATH.
query() { # desktop, mime
  env -i PATH="${APPS%/share/applications}/bin:$PATH" HOME="$STAGE/home" XDG_CONFIG_HOME="$STAGE/home/.config" XDG_DATA_HOME="$STAGE/home/.local/share" \
    XDG_CONFIG_DIRS="$STAGE/etc/xdg" XDG_DATA_DIRS="${APPS%/applications}" XDG_CURRENT_DESKTOP="$1" \
    xdg-mime query default "$2"
}

declare -A want=(
  [inode/directory]=dev.andromeda.Files.desktop
  [image/png]=dev.andromeda.Photos.desktop [image/jpeg]=dev.andromeda.Photos.desktop
  [application/pdf]=dev.andromeda.Viewer.desktop
  [audio/mpeg]=dev.andromeda.Player.desktop [audio/flac]=dev.andromeda.Player.desktop
  [video/mp4]=dev.andromeda.Player.desktop [video/x-matroska]=dev.andromeda.Player.desktop
  [text/plain]=dev.andromeda.TextEditor.desktop [text/markdown]=dev.andromeda.TextEditor.desktop
  [application/vnd.debian.binary-package]=dev.andromeda.AppStore.desktop [application/vnd.appimage]=dev.andromeda.AppStore.desktop
  [application/vnd.android.package-archive]=dev.andromeda.AppStore.desktop [application/x-xapk]=dev.andromeda.AppStore.desktop
)
for mime in "${!want[@]}"; do
  got=$(query andromeda "$mime")
  [[ $got == "${want[$mime]}" ]] || fail "$mime opens with '$got', not ${want[$mime]}"
done
got=$(query andromeda text/html)
[[ $got == zz-browser.desktop ]] || fail "a page opens with '$got', not the browser"
echo "PASS Andromeda defaults for ${#want[@]} types"

# Every default in the list names an installed app that declares that type.
while IFS='=' read -r mime id; do
  [[ -f $APPS/$id ]] || fail "$mime names $id, which the package does not install"
  grep -qE "^MimeType=(.*;)?$(sed 's/[.+]/\\&/g' <<< "$mime");" "$APPS/$id" || fail "$id does not declare $mime"
done < <(grep -v '^[#[]' "$APPS/andromeda-mimeapps.list" | grep .)
echo "PASS every default is installed and declares its type"

# Another desktop does not read andromeda-mimeapps.list: the plain list decides there.
got=$(query X-Other inode/directory)
[[ $got == other-files.desktop ]] || fail "another desktop opens folders with '$got', not the plain list's other-files.desktop"
echo "PASS other desktops keep their own defaults"
