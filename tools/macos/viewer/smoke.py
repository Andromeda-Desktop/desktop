"""Stage a local-only Viewer and exercise its registered open events on generated fixtures."""

import os
from pathlib import Path
import plistlib
import shutil
import subprocess
import sys
import tempfile
import time


HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
BUNDLE = "dev.andromeda.Viewer"
SERVICE = BUNDLE + ".Documents"
BUILD = ROOT / "apps/viewer/build-macos"
CAPTURES = Path(os.environ["RUNNER_TEMP"]) / "viewer-window"


def run(*args, **kwargs):
    return subprocess.run(args, check=True, timeout=60, **kwargs)


def sign(path, *extra):
    run("codesign", "--sign", "-", "--force", "--timestamp=none", *extra, path)


def stage(tmp):
    app = tmp / "Andromeda Viewer.app"
    contents = app / "Contents"
    service = contents / "XPCServices" / (SERVICE + ".xpc")
    binary = contents / "MacOS/andromeda-viewer"
    worker = service / "Contents/MacOS/andromeda-document-service"
    resources = contents / "Resources"
    binary.parent.mkdir(parents=True)
    worker.parent.mkdir(parents=True)
    shutil.copy2(BUILD / binary.name, binary)
    shutil.copy2(BUILD / "subprojects/andromeda-preview" / worker.name, worker)
    info = dict(CFBundlePackageType="APPL", CFBundleExecutable=binary.name, CFBundleIdentifier=BUNDLE,
                CFBundleName="Andromeda Viewer", CFBundleVersion="1", CFBundleShortVersionString="1.0",
                CFBundleIconFile="AppIcon.icns", LSMinimumSystemVersion="26.0", NSHighResolutionCapable=True,
                CFBundleDocumentTypes=[dict(CFBundleTypeRole="Viewer", LSHandlerRank="Alternate",
                                            LSItemContentTypes=["com.adobe.pdf", "public.png"])])
    (contents / "Info.plist").write_bytes(plistlib.dumps(info))
    xpc = dict(CFBundlePackageType="XPC!", CFBundleExecutable=worker.name, CFBundleIdentifier=SERVICE,
               CFBundleName="Documents", CFBundleVersion="1", CFBundleShortVersionString="1.0",
               XPCService={"ServiceType": "Application"})
    (service / "Contents/Info.plist").write_bytes(plistlib.dumps(xpc))
    run(ROOT / "tools/macos/bundle-libdesk.sh", app, "", binary)
    shutil.copytree(ROOT / "libdesk-ui/assets", resources / "assets", ignore=shutil.ignore_patterns("*-wallpaper.png"))
    catalog = resources / "translations/viewer"
    catalog.mkdir(parents=True)
    shutil.copy2(ROOT / "apps/viewer/translations/en.json", catalog)
    run(ROOT / "tools/macos/icns.py", ROOT / "apps/viewer/data/icons/dev.andromeda.Viewer.svg", resources / "AppIcon.icns")
    for dylib in (contents / "Frameworks").glob("*.dylib"):
        sign(dylib)
    entitlement = tmp / "document-service.plist"
    entitlement.write_bytes(plistlib.dumps({"com.apple.security.app-sandbox": True}))
    sign(service, "--entitlements", entitlement)
    sign(app)
    run("codesign", "--verify", "--deep", "--strict", app)
    actual = run("codesign", "-d", "--entitlements", "-", "--xml", service, stdout=subprocess.PIPE)
    if plistlib.loads(actual.stdout) != {"com.apple.security.app-sandbox": True}:
        raise RuntimeError("wrong private worker entitlements")
    moved = tmp / "Relocated apps" / app.name
    moved.parent.mkdir()
    return app.rename(moved)


def main(tmp):
    CAPTURES.mkdir(exist_ok=True)
    app = stage(tmp)
    check = tmp / "viewer-check"
    run("xcrun", "clang", "-fobjc-arc", "-framework", "AppKit", "-framework", "ImageIO",
        "-framework", "CoreText", "-framework", "CoreGraphics", HERE / "window-check.m", "-o", check)
    run(check, "fixtures", tmp)
    pdf, png = tmp / "Orbit – notes.pdf", tmp / "Picture – link.png"
    log = CAPTURES / "viewer.log"
    pid = None

    def capture(name, color):
        nonlocal pid
        shot = CAPTURES / (name + ".png")
        start = time.monotonic()
        until = start + 24
        while time.monotonic() < until:
            time.sleep(0.5)
            result = subprocess.run([check, "window", app], capture_output=True, text=True, timeout=5)
            if result.returncode:
                continue
            current, window = result.stdout.strip().split()
            if pid is None:
                pid = current
            elif current != pid:
                raise RuntimeError("a warm open started another process")
            if subprocess.run(["screencapture", "-x", "-o", "-l", window, shot], timeout=5).returncode:
                continue
            if subprocess.run([check, "verify", shot, color], timeout=5).returncode == 0:
                print(f"PASS {name} pid={pid} window={window} observed after {time.monotonic() - start:.1f}s", flush=True)
                return
        raise RuntimeError(f"no matching {name} window pixels")

    try:
        run("open", "-a", app, "--stdout", log, "--stderr", CAPTURES / "viewer.err", pdf, cwd=tmp)
        capture("cold-pdf", "blue")
        find = subprocess.run([check, "find", app, pid], timeout=5)
        if find.returncode == 77:
            print("SKIP keyboard search: runner does not allow posting key events", flush=True)
        else:
            find.check_returncode()
            capture("found-page-two", "orange")
        run("open", "-a", app, png, cwd=tmp)
        capture("warm-png", "green")
    finally:
        if pid:
            subprocess.run([check, "quit", app, pid], timeout=5)
        for path in (log, CAPTURES / "viewer.err"):
            if path.exists():
                print(path.read_text(errors="replace")[-3000:])


if __name__ == "__main__":
    if sys.platform != "darwin":
        raise SystemExit("requires a macOS desktop session")
    with tempfile.TemporaryDirectory(prefix="viewer-launch-") as tmp:
        main(Path(tmp))
