#!/usr/bin/env python3
"""Fetches arm64 macOS Homebrew bottles of the andromeda-ui and terminal dependencies, with their runtime dependencies,
into a sysroot for cross-builds: headers, dylibs and pkg-config files under PREFIX (default ~/.cache/andromeda-mac/deps).
Also writes PREFIX/../cross.ini, the meson cross file for arm64-apple-macos26 with the xtool Darwin SDK (DARWIN_SDK).
Cairo is built from source instead: its bottle links X11 and xcb, which a Mac app never uses.
--media adds the Player's media stack: FFmpeg and mpv built from pinned sources under the LGPL against the libplacebo,
libass and dav1d bottles (Homebrew's ffmpeg and mpv are GPL), cached in PREFIX/../media by recipe hash.
PREFIX/share/licenses/Inventory.json gives each dylib in PREFIX/lib its sha256, source, licence and notice file.
Usage: deps.py [--media] [PREFIX]"""
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
import tarfile
import tempfile
import time
import urllib.error
import urllib.request
import zipfile

ROOTS = ["glib", "cairo", "pango", "harfbuzz", "freetype", "fontconfig", "fribidi", "librsvg", "libxkbcommon",
         "webp", "jpeg-xl", "md4c", "nlohmann-json", "tomlplusplus", "qrencode"]
# Floating-point std::from_chars needs macOS 26 libc++; the bottles match the target.
TAG = "arm64_tahoe"
TARGET = "arm64-apple-macos26"
SDK = os.environ.get("DARWIN_SDK", os.path.expanduser(
    "~/.swiftpm/swift-sdks/darwin.artifactbundle/Developer/Platforms/MacOSX.platform/Developer/SDKs/MacOSX.sdk"))
# ANGLE (BSD-3-Clause) with the Metal backend gives macOS its EGL and GLES; kivy/angle-builder pins chromium/7151.
ANGLE_URL = "https://github.com/kivy/angle-builder/releases/download/chromium-7151_rev1/angle-macos-arm64.tar.gz"
ANGLE_SHA256 = "fea89ee72ebb3426ef8fd5ec90db463f9b06beb74ea858a1091bcef5a2e99b73"
API = "https://formulae.brew.sh/api/formula/{}.json"
MEDIA = "--media" in sys.argv[1:]
ARGS = [arg for arg in sys.argv[1:] if arg != "--media"]
PREFIX = os.path.abspath(os.path.expanduser(ARGS[0] if ARGS else "~/.cache/andromeda-mac/deps"))
CACHE = os.path.join(os.path.dirname(PREFIX), "bottles")
MEDIA_ROOTS = ["libplacebo", "libass", "dav1d"]
FFMPEG = ("https://ffmpeg.org/releases/ffmpeg-9.1.tar.xz",
          "1a4d394ae63d190a526cd052eb4415c156b5c5e2df37efab41a7de0b8fde2433", "LGPL-2.1-or-later")
MPV = ("https://github.com/mpv-player/mpv/archive/refs/tags/v0.42.0.tar.gz",
       "bcfebbfa2b65a6d88dc97ea18117831072373e38b5785a2afb874ed4df5070dd", "LGPL-2.1-or-later")
# --disable-autodetect also drops threads, so pthreads is named. No --enable-gpl, --enable-version3 or --enable-nonfree.
FFMPEG_FLAGS = ["--enable-shared", "--disable-static", "--disable-programs", "--disable-doc", "--disable-debug",
                "--disable-avdevice", "--disable-autodetect", "--enable-pthreads", "--enable-videotoolbox",
                "--enable-audiotoolbox", "--enable-libdav1d", "--enable-zlib"]
# The Player draws through the render API on its own ANGLE context (plain-gl); its Cocoa code owns the window.
# mpv defaults to b_lundef=false, which on Darwin defers a missing symbol to dlopen in the Player.
MPV_FLAGS = ["-Dgpl=false", "-Dlibmpv=true", "-Dcplayer=false", "-Dbuild-date=false", "-Dtests=false",
             "-Dauto_features=disabled", "-Db_lundef=true", "-Dgl=enabled", "-Dplain-gl=enabled", "-Dcoreaudio=enabled",
             "-Diconv=enabled", "-Dzlib=enabled", "-Dlcms2=enabled", "-Dvector=enabled"]
# mpv compiles osdep/utils-mac.c (plain CoreFoundation) only with cocoa, which needs its Swift build, yet the
# CoreAudio output calls it: (file, text, replacement), each text found exactly once.
MPV_PATCHES = [("meson.build", "                     'audio/out/ao_coreaudio_utils.c')\nendif\n",
                "                     'audio/out/ao_coreaudio_utils.c')\n"
                "    if not features['cocoa']\n        sources += files('osdep/utils-mac.c')\n    endif\nendif\n")]
# A formula's licence covers its programs too; by dylib name before the first dot, the licence of that library
# alone, checked in its source.
LIBRARY_LICENCE = {
    "libfribidi": "LGPL-2.1-or-later",  # fribidi: the GPL files are bin/getopt*.c, linked only into its programs
    "libintl": "LGPL-2.1-or-later",  # gettext: gettext-runtime/intl; libgettextpo, libtextstyle stay GPL
    "libasprintf": "LGPL-2.1-or-later",  # gettext: gettext-runtime/libasprintf
    "liblzma": "0BSD",  # xz: COPYING; the GPL files are the xzgrep, xzdiff, xzless and xzmore scripts
}
LICENCE_FILE = re.compile(r"(COPYING|LICEN[CS]E|NOTICE|COPYRIGHT|UNLICENSE)", re.IGNORECASE)
# Dylib basename -> where it came from, for Inventory.json.
ORIGIN = {}


def urlopen(req, attempts=5):
    """urlopen that retries a server-side failure (429, 5xx, no connection), waiting 2, 4, 8 and 16 s."""
    for attempt in range(attempts):
        try:
            return urllib.request.urlopen(req, timeout=60)
        except urllib.error.HTTPError as e:
            if e.code != 429 and e.code < 500 or attempt == attempts - 1:
                raise
            reason = f"HTTP {e.code}"
        except (urllib.error.URLError, TimeoutError) as e:
            if attempt == attempts - 1:
                raise
            reason = str(e)
        url = req.full_url if isinstance(req, urllib.request.Request) else req
        print(f"{url}: {reason}, retrying in {2 << attempt} s", file=sys.stderr)
        time.sleep(2 << attempt)


def fetch(url, path, auth=False):
    req = urllib.request.Request(url, headers={"Authorization": "Bearer QQ=="} if auth else {})
    with urlopen(req) as r, open(path + ".part", "wb") as f:
        shutil.copyfileobj(r, f)
    os.replace(path + ".part", path)


def verified(url, sha256):
    path = os.path.join(CACHE, f"{sha256[:16]}-{os.path.basename(url)}")
    if not os.path.exists(path):
        fetch(url, path)
    with open(path, "rb") as f:
        if hashlib.sha256(f.read()).hexdigest() != sha256:
            sys.exit(f"{path}: sha256 mismatch")
    return path


def licence_files(root):
    """The licence texts at the top of a source tree or keg, else those in its share/doc/NAME."""
    def found(d):
        return [os.path.join(d, f) for f in sorted(os.listdir(d))
                if LICENCE_FILE.match(f) and os.path.isfile(os.path.join(d, f))]

    doc = os.path.join(root, "share", "doc")
    docs = [os.path.join(doc, d) for d in sorted(os.listdir(doc)) if os.path.isdir(os.path.join(doc, d))] \
        if os.path.isdir(doc) else []
    return found(root) or [path for d in docs for path in found(d)]


def source_licences(src, into):
    """The licence texts at the top of a formula's source archive or in its LICENSES/, extracted into INTO."""
    if not src.get("checksum"):
        return []
    def wanted(name):
        p = name.split("/")
        return len(p) == 2 and LICENCE_FILE.match(p[1]) or len(p) == 3 and p[1] == "LICENSES"

    archive = verified(src["url"], src["checksum"])
    if zipfile.is_zipfile(archive):
        with zipfile.ZipFile(archive) as z:
            names = [i.filename for i in z.infolist() if not i.is_dir() and wanted(i.filename)]
            for name in names:
                z.extract(name, into)
        return [os.path.join(into, name) for name in names]
    with tarfile.open(archive) as tar:
        members = [m for m in tar.getmembers() if m.isfile() and wanted(m.name)]
        tar.extractall(into, members=members, filter="data")
    return [os.path.join(into, m.name) for m in members]


def record(name, header, files, libs, licence, source, base=PREFIX):
    """Writes BASE/share/licenses/NAME/NOTICE.txt and returns the origin of each lib. Without a licence text there is
    no notice file, so staging an app that ships one of LIBS fails."""
    notice = os.path.join(name, "NOTICE.txt")
    if files:
        os.makedirs(os.path.join(base, "share", "licenses", name), exist_ok=True)
        with open(os.path.join(base, "share", "licenses", notice), "w") as out:
            out.write(header + "\n")
            for path in files:
                with open(path, errors="replace") as f:
                    out.write(f"\n==> {os.path.basename(path)} <==\n{f.read()}")
    else:
        print(f"{name}: no licence text, its dylibs cannot ship", file=sys.stderr)
    origin = {lib: {"source": source, "licence": LIBRARY_LICENCE.get(lib.split(".")[0]) or licence or "NOASSERTION",
                    "notice": notice} for lib in libs}
    ORIGIN.update(origin)
    return origin


def dylibs(lib_dir):
    return sorted(f for f in os.listdir(lib_dir) if f.endswith(".dylib")) if os.path.isdir(lib_dir) else []


def run(args, log, failure_logs=(), **kwargs):
    """Runs a build step with its output in LOG; on failure prints the end of LOG and FAILURE_LOGS, then exits."""
    with open(log, "w") as out:
        result = subprocess.run(args, stdout=out, stderr=subprocess.STDOUT, **kwargs)
    if result.returncode:
        for path in [log, *failure_logs]:
            if os.path.exists(path):
                with open(path, errors="replace") as f:
                    print(f"==> {path} <==\n" + "".join(f.readlines()[-60:]), file=sys.stderr)
        sys.exit(f"{args[0]} failed ({result.returncode})")


def angle(pc_dir):
    path = os.path.join(CACHE, f"angle-{ANGLE_SHA256[:16]}.tar.gz")
    if not os.path.exists(path):
        fetch(ANGLE_URL, path)
    with open(path, "rb") as f:
        if hashlib.sha256(f.read()).hexdigest() != ANGLE_SHA256:
            sys.exit(f"{path}: sha256 mismatch")
    with tempfile.TemporaryDirectory() as tmp, tarfile.open(path) as tar:
        tar.extractall(tmp, filter="data")
        record("angle", f"ANGLE chromium/7151 (BSD-3-Clause)\nbuild: {ANGLE_URL} sha256 {ANGLE_SHA256}",
               [os.path.join(tmp, "LICENSE")], ["libEGL.dylib", "libGLESv2.dylib"], "BSD-3-Clause",
               f"https://chromium.googlesource.com/angle/angle/+/chromium/7151; build {ANGLE_URL} sha256 {ANGLE_SHA256}")
        for h in ("EGL", "GLES2", "GLES3", "KHR"):
            shutil.copytree(os.path.join(tmp, "include", h), os.path.join(PREFIX, "include", h), dirs_exist_ok=True)
        os.makedirs(os.path.join(PREFIX, "share", "licenses", "angle"), exist_ok=True)
        shutil.copy(os.path.join(tmp, "LICENSE"), os.path.join(PREFIX, "share", "licenses", "angle"))
        for lib, pc in (("EGL", "egl"), ("GLESv2", "glesv2")):
            dst = os.path.join(PREFIX, "lib", f"lib{lib}.dylib")
            shutil.copy(os.path.join(tmp, f"lib{lib}.dylib"), dst)
            # The release names itself ./libX.dylib; the app bundle (step 11) puts it on the rpath and re-signs it.
            subprocess.run(["llvm-install-name-tool", "-id", f"@rpath/lib{lib}.dylib", dst], check=True)
            with open(os.path.join(pc_dir, pc + ".pc"), "w") as f:
                f.write(f"prefix={PREFIX}\nName: {pc}\nDescription: ANGLE {lib} (Metal)\nVersion: 7151\n"
                        f"Libs: -L${{prefix}}/lib -l{lib}\nCflags: -I${{prefix}}/include\n")
    print("angle chromium-7151")


def cairo(info, cross):
    """Builds the bottle's cairo version without xlib and xcb; quartz stays, as the pangocairo bottle calls it."""
    version, src = info["versions"]["stable"], info["urls"]["stable"]
    tarball = verified(src["url"], src["checksum"])
    before = set(dylibs(os.path.join(PREFIX, "lib")))
    with tempfile.TemporaryDirectory(dir="/var/tmp") as tmp:
        with tarfile.open(tarball) as tar:
            tar.extractall(tmp, filter="data")
        source, build = os.path.join(tmp, f"cairo-{version}"), os.path.join(tmp, "build")
        setup = subprocess.run(["meson", "setup", build, source, "--cross-file", cross, "--prefix", PREFIX, "--libdir", "lib",
                        "--buildtype=release", "-Dxlib=disabled", "-Dxcb=disabled", "-Dquartz=enabled",
                        "-Dtests=disabled", "-Dspectre=disabled", "-Dsymbol-lookup=disabled", "-Dlzo=disabled",
                        "-Dglib=enabled", "-Dfontconfig=enabled", "-Dfreetype=enabled", "-Dpng=enabled"],
                       stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        if setup.returncode:
            log = os.path.join(build, "meson-logs", "meson-log.txt")
            tail = open(log).read().splitlines()[-40:] if os.path.exists(log) else []
            sys.exit("cairo: meson setup failed\n" + "\n".join(setup.stdout.splitlines()[-20:])
                     + "\n--- meson-log.txt tail ---\n" + "\n".join(tail))
        subprocess.run(["meson", "install", "-C", build, "--quiet"], check=True, stdout=subprocess.DEVNULL)
        source_ref = f"{src['url']} sha256 {src['checksum']}"
        record("cairo", f"cairo {version} ({info['license']}), built without X11\nsource: {source_ref}",
               licence_files(source), sorted(set(dylibs(os.path.join(PREFIX, "lib"))) - before), info["license"],
               source_ref)
    print("cairo", version, "(source, no X11)")


def closure(infos, roots):
    order = []

    def visit(name):
        if name not in order:
            for dep in infos[name]["dependencies"]:
                visit(dep)
            order.append(name)

    for root in roots:
        visit(root)
    return order


def bottle_of(info):
    files = info["bottle"]["stable"]["files"]
    bottle = files.get(TAG) or files.get("all")
    if not bottle:
        sys.exit(f"{info['name']}: no {TAG} bottle")
    return bottle


def extract_source(url, sha256, into):
    with tarfile.open(verified(url, sha256)) as tar:
        (top,) = {member.name.split("/")[0] for member in tar.getmembers()}
        tar.extractall(into, filter="data")
    return os.path.join(into, top)


def build_media(dest, cross):
    """FFmpeg, then libmpv against it, installed into DEST with their notices and DEST/origins.json."""
    env = {**os.environ, "PKG_CONFIG_LIBDIR": f"{PREFIX}/lib/pkgconfig:{PREFIX}/share/pkgconfig"}
    origins = {}
    with tempfile.TemporaryDirectory(dir="/var/tmp") as tmp:
        src = extract_source(*FFMPEG[:2], tmp)
        flags = f"-target {TARGET} -isysroot {SDK}"
        configure = ["./configure", f"--prefix={dest}", "--install-name-dir=@rpath", "--enable-cross-compile",
                     "--target-os=darwin", "--arch=aarch64", "--cc=clang", "--cxx=clang++", "--nm=llvm-nm",
                     "--ar=llvm-ar", "--ranlib=llvm-ranlib", "--strip=llvm-strip", "--pkg-config=pkg-config",
                     f"--extra-cflags={flags} -I{PREFIX}/include", f"--extra-ldflags={flags} -fuse-ld=lld -L{PREFIX}/lib",
                     *FFMPEG_FLAGS]
        run(configure, os.path.join(tmp, "ffmpeg-configure.log"), [os.path.join(src, "ffbuild", "config.log")],
            cwd=src, env=env)
        with open(os.path.join(src, "config.h")) as f:
            licence = re.search(r'#define FFMPEG_LICENSE "([^"]*)"', f.read())
        if not licence or licence.group(1) != "LGPL version 2.1 or later":
            sys.exit(f"ffmpeg: configured licence is {licence and licence.group(1)!r}, not LGPL 2.1 or later")
        run(["make", f"-j{os.cpu_count()}", "install"], os.path.join(tmp, "ffmpeg-make.log"), cwd=src, env=env)
        origins |= record("ffmpeg", f"FFmpeg ({FFMPEG[2]})\nsource: {FFMPEG[0]} sha256 {FFMPEG[1]}\n"
                          f"configure: {' '.join(FFMPEG_FLAGS)}", licence_files(src), dylibs(os.path.join(dest, "lib")),
                          FFMPEG[2], f"{FFMPEG[0]} sha256 {FFMPEG[1]}", dest)
        print("ffmpeg", os.path.basename(src), "(source, LGPL)")

        src, build = extract_source(*MPV[:2], tmp), os.path.join(tmp, "mpv-build")
        for name, text, replacement in MPV_PATCHES:
            with open(os.path.join(src, name)) as f:
                content = f.read()
            if content.count(text) != 1:
                sys.exit(f"mpv: patch text not found exactly once in {name}")
            with open(os.path.join(src, name), "w") as f:
                f.write(content.replace(text, replacement))
        before = set(dylibs(os.path.join(dest, "lib")))
        run(["meson", "setup", build, src, "--cross-file", cross, "--prefix", dest, "--libdir", "lib",
             "--buildtype=release", f"-Dpkg_config_path={dest}/lib/pkgconfig", *MPV_FLAGS],
            os.path.join(tmp, "mpv-setup.log"), [os.path.join(build, "meson-logs", "meson-log.txt")], env=env)
        with open(os.path.join(build, "config.h")) as f:
            if not re.search(r"(?m)^#define HAVE_GPL 0$", f.read()):
                sys.exit("mpv: config.h does not show HAVE_GPL 0")
        run(["meson", "install", "-C", build], os.path.join(tmp, "mpv-install.log"), env=env)
        origins |= record("mpv", f"mpv ({MPV[2]}), built -Dgpl=false\nsource: {MPV[0]} sha256 {MPV[1]}\n"
                          f"meson: {' '.join(MPV_FLAGS)}\n"
                          f"modified: {', '.join(name for name, _, _ in MPV_PATCHES)} also compiles osdep/utils-mac.c "
                          "for the CoreAudio output without cocoa", licence_files(src),
                          sorted(set(dylibs(os.path.join(dest, "lib"))) - before), MPV[2], f"{MPV[0]} sha256 {MPV[1]}",
                          dest)
        print("mpv", os.path.basename(src), "(source, LGPL)")
    with open(os.path.join(dest, "origins.json"), "w") as f:
        json.dump(origins, f, indent=2)


def media(infos, cross):
    """Builds FFmpeg and mpv once per recipe (pins, flags and the bottles they link) and merges them into PREFIX."""
    bottles = {name: bottle_of(infos[name])["sha256"] for name in closure(infos, MEDIA_ROOTS)}
    recipe = json.dumps([FFMPEG, MPV, FFMPEG_FLAGS, MPV_FLAGS, MPV_PATCHES, TARGET, sorted(bottles.items())])
    dest = os.path.join(os.path.dirname(PREFIX), "media", hashlib.sha256(recipe.encode()).hexdigest()[:16])
    if not os.path.exists(os.path.join(dest, "origins.json")):
        shutil.rmtree(dest, ignore_errors=True)
        build_media(dest, cross)
    for old in os.listdir(os.path.dirname(dest)):
        if old != os.path.basename(dest):
            shutil.rmtree(os.path.join(os.path.dirname(dest), old))
    for sub in ("include", "lib", os.path.join("share", "licenses")):
        shutil.copytree(os.path.join(dest, sub), os.path.join(PREFIX, sub), dirs_exist_ok=True, symlinks=True)
    pc_dir = os.path.join(PREFIX, "lib", "pkgconfig")
    for name in os.listdir(os.path.join(dest, "lib", "pkgconfig")):
        path = os.path.join(pc_dir, name)
        with open(path) as f:
            text = f.read().replace(dest, PREFIX)
        with open(path, "w") as f:
            f.write(text)
    with open(os.path.join(dest, "origins.json")) as f:
        ORIGIN.update(json.load(f))
    print("media", os.path.basename(dest))


def inventory():
    lib, out = os.path.join(PREFIX, "lib"), {}
    for name in dylibs(lib):
        if name not in ORIGIN:
            sys.exit(f"{name}: in {lib} with no recorded origin")
        with open(os.path.join(lib, name), "rb") as f:
            out[name] = {"sha256": hashlib.sha256(f.read()).hexdigest(), **ORIGIN[name]}
    with open(os.path.join(PREFIX, "share", "licenses", "Inventory.json"), "w") as f:
        json.dump(out, f, indent=2)


def formula(name):
    with urlopen(API.format(name)) as r:
        return json.load(r)


def resolve(roots):
    seen, order = {}, []

    def visit(name):
        if name in seen:
            return
        seen[name] = formula(name)
        for dep in seen[name]["dependencies"]:
            visit(dep)
        order.append(name)

    for root in roots:
        visit(root)
    return seen, order


def main():
    if not os.path.isdir(SDK):
        sys.exit(f"no Darwin SDK at {SDK}: run 'xtool sdk' (needs Xcode.xip) or set DARWIN_SDK")
    # cross.ini marks a complete sysroot (just macos-check skips this script when it exists): it lands last.
    cross = os.path.join(os.path.dirname(PREFIX), "cross.ini")
    if os.path.exists(cross):
        os.remove(cross)
    os.makedirs(CACHE, exist_ok=True)
    shutil.rmtree(PREFIX, ignore_errors=True)
    os.makedirs(PREFIX)
    infos, order = resolve(ROOTS + (MEDIA_ROOTS if MEDIA else []))
    for name in order:
        if name == "cairo":
            continue
        info, bottle = infos[name], bottle_of(infos[name])
        path = os.path.join(CACHE, f"{name}-{bottle['sha256'][:16]}.tar.gz")
        if not os.path.exists(path):
            fetch(bottle["url"], path, auth=True)
        # A bottle holds NAME/VERSION/{include,lib,share}; its contents merge into PREFIX like a Homebrew prefix.
        with tempfile.TemporaryDirectory() as tmp, tarfile.open(path) as tar:
            tar.extractall(tmp, filter="data")
            (version,) = os.listdir(os.path.join(tmp, name))
            keg = os.path.join(tmp, name, version)
            src = info["urls"]["stable"]
            source = f"{src['url']}" + (f" sha256 {src['checksum']}" if src.get("checksum") else "")
            source += f"; bottle {bottle['url']} sha256 {bottle['sha256']}"
            libs = dylibs(os.path.join(keg, "lib"))
            texts = licence_files(keg) or (source_licences(src, os.path.join(tmp, "source")) if libs else [])
            header = f"{name} {version} ({info['license']})"
            header += "".join(f"\n{lib}: {LIBRARY_LICENCE[lib.split('.')[0]]}" for lib in libs
                              if lib.split(".")[0] in LIBRARY_LICENCE)
            record(name, f"{header}\nsource: {source}", texts, libs, info["license"], source)
            shutil.copytree(keg, PREFIX, dirs_exist_ok=True, symlinks=True)
        print(name, version)
    # Bottle .pc files name @@HOMEBREW_PREFIX@@/opt/NAME and @@HOMEBREW_CELLAR@@/NAME/VERSION; all merge into PREFIX.
    pc_dir = os.path.join(PREFIX, "lib", "pkgconfig")
    pcs = {os.path.realpath(os.path.join(d, f)) for d in (pc_dir, os.path.join(PREFIX, "share", "pkgconfig"))
           if os.path.isdir(d) for f in os.listdir(d) if f.endswith(".pc")}
    for p in pcs:
        text = open(p).read()
        text = re.sub(r"@@HOMEBREW_CELLAR@@/[^/\s]+/[^/\s]+|@@HOMEBREW_PREFIX@@(/opt/[^/\s]+)?", PREFIX, text)
        text = re.sub(r"(?m)^prefix=.*$", f"prefix={PREFIX}", text)
        open(p, "w").write(text)
    # Homebrew takes these from macOS itself (uses_from_macos), so no bottle ships their .pc files.
    sdk_libs = {"zlib": "-lz", "bzip2": "-lbz2", "expat": "-lexpat", "libffi": "-lffi", "libxml-2.0": "-lxml2",
                "libcurl": "-lcurl"}
    sdk_include = {"libffi": "-I=/usr/include/ffi", "libxml-2.0": "-I=/usr/include/libxml2"}
    for name, lib in sdk_libs.items():
        with open(os.path.join(pc_dir, name + ".pc"), "w") as f:
            f.write(f"Name: {name}\nDescription: from the macOS SDK\nVersion: 99\nLibs: {lib}\n"
                    f"Cflags: {sdk_include.get(name, '')}\n")
    shutil.copytree(os.environ.get("STB_INCLUDE", "/usr/include/stb"), os.path.join(PREFIX, "include", "stb"), dirs_exist_ok=True)
    angle(pc_dir)

    # The SDK may be newer than the target (xtool ships 27): a call into a newer API must fail the build.
    flags = f"['-target', '{TARGET}', '-isysroot', '{SDK}']"
    with open(cross + ".part", "w") as f:
        f.write(f"""[binaries]
c = ['clang'] + {flags}
cpp = ['clang++'] + {flags}
objc = ['clang'] + {flags}
objcpp = ['clang++'] + {flags}
ar = 'llvm-ar'
strip = 'llvm-strip'
pkg-config = 'pkg-config'

[built-in options]
c_args = ['-isystem', '{PREFIX}/include', '-Werror=unguarded-availability-new']
cpp_args = ['-isystem', '{PREFIX}/include', '-Werror=unguarded-availability-new']
objc_args = ['-isystem', '{PREFIX}/include', '-Werror=unguarded-availability-new']
objcpp_args = ['-isystem', '{PREFIX}/include', '-Werror=unguarded-availability-new']
c_link_args = ['-fuse-ld=lld', '-L{PREFIX}/lib']
cpp_link_args = ['-fuse-ld=lld', '-L{PREFIX}/lib']
objc_link_args = ['-fuse-ld=lld', '-L{PREFIX}/lib']
objcpp_link_args = ['-fuse-ld=lld', '-L{PREFIX}/lib']

[properties]
pkg_config_libdir = ['{PREFIX}/lib/pkgconfig', '{PREFIX}/share/pkgconfig']

[host_machine]
system = 'darwin'
subsystem = 'macos'
kernel = 'xnu'
cpu_family = 'aarch64'
cpu = 'arm64'
endian = 'little'
""")
    cairo(infos["cairo"], cross + ".part")
    if MEDIA:
        media(infos, cross + ".part")
    inventory()
    os.replace(cross + ".part", cross)


if __name__ == "__main__":
    main()
