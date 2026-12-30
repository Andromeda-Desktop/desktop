#!/usr/bin/env bash
# Stage synthetic Mach-O images on Linux. No Apple SDK, Player build, signing or playback.
set -euo pipefail
root=$(cd "$(dirname "$0")/../.." && pwd)
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
cd "$tmp"
prefix=$tmp/deps
mkdir -p "$prefix"/{lib,share/{fontconfig/conf.avail,licenses/angle}} "Output with spaces"
printf 'fixture\n' > "$prefix/share/licenses/angle/LICENSE"
for name in 05-macos 10-hinting-slight 10-scale-bitmap-fonts 30-metric-aliases 40-nonlatin 45-generic 45-latin \
    48-spacing 49-sansserif 60-generic 60-latin 65-nonlatin 80-delicious 90-synthetic; do
  printf '<fontconfig/>\n' > "$prefix/share/fontconfig/conf.avail/$name.conf"
done
printf '.globl _main\n_main: ret\n' | llvm-mc -triple=arm64-apple-macos -filetype=obj -o main.o
link=(ld64.lld -arch arm64 -platform_version macos 26.0 26.0 -headerpad_max_install_names -no_adhoc_codesign)
for name in libavutil.60 libavformat.62 libfixture.1 libmpv.2 libunused.1; do
  extra=()
  if [[ $name == libavformat.62 ]]; then extra=("$prefix/lib/libavutil.60.dylib"); fi
  if [[ $name == libmpv.2 ]]; then extra=("$prefix/lib/libfixture.1.dylib" "$prefix/lib/libavutil.60.dylib"); fi
  "${link[@]}" -dylib -install_name "/opt/homebrew/lib/$name.dylib" -o "$prefix/lib/$name.dylib" main.o "${extra[@]}"
done
"${link[@]}" -o launcher main.o "$prefix/lib/libavformat.62.dylib"
python3 - <<'PY'
import hashlib, json, pathlib
libs = pathlib.Path("deps/lib").glob("*.dylib")
lock = {p.name: {"source": "test assembly", "notice": "angle/LICENSE", "licence": "MIT OR GPL-2.0-only",
                 "sha256": hashlib.sha256(p.read_bytes()).hexdigest()} for p in libs}
pathlib.Path("lock.json").write_text(json.dumps(lock))
lock["libfixture.1.dylib"]["licence"] = "LGPL-2.1-or-later AND GPL-2.0-or-later"
pathlib.Path("gpl.json").write_text(json.dumps(lock))
PY
stage() { python3 "$root/tools/stage-macos.py" launcher "$prefix" "${2:-lock.json}" "$1"; }
stage "Output with spaces"
app="Output with spaces/Andromeda Player.app"
test -e "$app/Contents/Frameworks/libfixture.1.dylib"
test ! -e "$app/Contents/Frameworks/libunused.1.dylib"
python3 -c 'import json, sys; assert "libunused.1.dylib" not in json.load(open(sys.argv[1]))' \
  "$app/Contents/Resources/licenses/Inputs.json"
if [ ! -d "$app/Contents/Resources/assets" ]; then
  echo "missing bundled toolkit assets" >&2
  exit 1
fi
for asset in fonts/noctalia-tabler.ttf fonts/lock/JetBrainsMono-Variable.ttf translations/en.json andromeda.svg; do
  cmp "$root/andromeda-ui/assets/$asset" "$app/Contents/Resources/assets/$asset"
done
test ! -e "$app/Contents/Resources/assets/andromeda-wallpaper.png"
test ! -e "$app/Contents/Resources/assets/live"
test ! -e "$app/Contents/MacOS/andromeda-app-updater"
"${link[@]}" -o andromeda-app-updater main.o
mkdir helper
python3 "$root/tools/stage-macos.py" launcher "$prefix" lock.json helper --helper andromeda-app-updater
test -x "helper/Andromeda Player.app/Contents/MacOS/andromeda-app-updater"

python3 - "$app" <<'PY'
import pathlib, plistlib, sys
app = pathlib.Path(sys.argv[1])
info = plistlib.loads((app / "Contents/Info.plist").read_bytes())
assert info["CFBundleIdentifier"] == "dev.andromeda.Player"
assert info["CFBundleExecutable"] == "andromeda-player"
assert info["CFBundleDocumentTypes"] == [{"CFBundleTypeRole": "Viewer", "LSHandlerRank": "Alternate",
                                        "LSItemContentTypes": ["public.mp3", "public.mpeg-4"]}]
PY
reject() {
  if stage "$1" "${3:-lock.json}" > error 2>&1; then echo "unexpected success: $2"; exit 1; fi
  grep -F "$2" error
}
reject "Output with spaces" "refusing to overwrite"
mkdir bad
reject bad "licence not permitted in the bundle: libfixture.1.dylib" gpl.json
test ! -e "bad/Andromeda Player.app"
mv "$prefix/lib/libfixture.1.dylib" missing
reject bad "libfixture.1.dylib"
mv missing "$prefix/lib/libfixture.1.dylib"
python3 - "$root/tools" "$app" <<'PYTEST'
import json, pathlib, plistlib, runpy, subprocess, sys
sys.path.insert(0, sys.argv[1])
stage = runpy.run_path(sys.argv[1] + "/stage-macos.py")
contents = pathlib.Path(sys.argv[2]).resolve() / "Contents"
info = plistlib.loads((contents / "Info.plist").read_bytes())
lock = json.loads((contents / "Resources/licenses/Inputs.json").read_text())
target = stage["definition"]("player")[0]["candidates"]["macos-arm64"]


def reject(reason):
    try:
        stage["verify"](contents, info, target, lock)
    except ValueError as error:
        assert reason in str(error), error
        print("Rejected:", reason)
        return
    raise AssertionError("expected " + reason)


font = contents / "Resources/assets/fonts/noctalia-tabler.ttf"
original_font = font.read_bytes()
font.unlink()
reject("noctalia-tabler.ttf")
font.write_bytes(original_font)

direct = stage["loads"](contents / "MacOS/andromeda-player", True)
assert "libavutil.60.dylib" not in direct, direct
avformat = contents / "Frameworks/libavformat.62.dylib"
original_avformat = avformat.read_bytes()
subprocess.run(["llvm-install-name-tool", "-change", "@rpath/libavutil.60.dylib",
                "@rpath/libfixture.1.dylib", avformat], check=True)
reject("missing launch-time dependency: libavutil")
avformat.write_bytes(original_avformat)

helper = contents / "Frameworks/libfixture.1.dylib"
helper.rename("missing")
reject("library inventory mismatch")
pathlib.Path("missing").rename(helper)
helper.write_bytes(b"not a Mach-O file")
reject("not a thin arm64 image")
subprocess.run(["llvm-install-name-tool", "-change", "@rpath/libavformat.62.dylib",
                "/opt/homebrew/lib/libavformat.62.dylib", contents / "MacOS/andromeda-player"], check=True)
reject("external dependency")
PYTEST
printf 'changed' >> "$prefix/lib/libmpv.2.dylib"
reject bad "hash mismatch"
test ! -e "bad/Andromeda Player.app"
echo "Player macOS staging fixtures passed"
