"""Run the private document worker against generated fixtures, not user files."""

from pathlib import Path
import os
import platform
import shutil
import plistlib
import subprocess
import tempfile


HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
FILES = ROOT / "libdesk-app/src/files"
HOST_ID = "dev.andromeda.ViewerProbe"
WORKER_ID = "dev.andromeda.Viewer.Documents"
PREVIEW = ROOT / "andromeda-preview"
VIEWER = ROOT / "apps/viewer/src"


def run(*args):
    subprocess.run(args, check=True, timeout=90)


def build(bundle, identifier, executable, out, worker=False):
    contents = bundle / "Contents"
    binary = contents / "MacOS" / executable
    binary.parent.mkdir(parents=True)
    info = {
        "CFBundleExecutable": executable,
        "CFBundleIdentifier": identifier,
        "CFBundleName": executable,
        "CFBundlePackageType": "XPC!" if worker else "APPL",
        "CFBundleVersion": "1",
        "CFBundleShortVersionString": "1.0",
        "LSMinimumSystemVersion": "26.0",
    }
    if worker:
        info["XPCService"] = {"ServiceType": "Application"}
    (contents / "Info.plist").write_bytes(plistlib.dumps(info))
    if worker:
        shutil.copy2(out / "andromeda-document-service", binary)
    else:
        run("xcrun", "clang++", "-std=c++23", "-arch", "arm64", "-mmacosx-version-min=26.0", "-fobjc-arc",
            "-I", FILES, "-I", VIEWER, "-I", PREVIEW / "src", "-Wall", "-Werror",
            HERE / "host.mm", VIEWER / "document_model.cpp", FILES / "document_snapshot_macos.mm",
            out / "libpreview_documents.a", "-framework", "CoreText", "-framework", "Foundation",
            "-framework", "CoreGraphics", "-framework", "ImageIO", "-o", binary)
    return binary


def main():
    if platform.system() != "Darwin" or platform.machine() != "arm64":
        raise SystemExit("The document probe requires Apple Silicon macOS 26 or newer")
    with tempfile.TemporaryDirectory(prefix="viewer-document-") as tmp:
        os.environ["MACOSX_DEPLOYMENT_TARGET"] = "26.0"
        out = Path(tmp) / "build"
        # Meson 1.7 validates ObjC++ against the C++ default before applying the target's -std=c++23.
        run(ROOT / "tools/build.sh", "meson", "setup", out, PREVIEW, "--buildtype=release", "-Dcpp_std=c++20")
        run(ROOT / "tools/build.sh", "ninja", "-C", out)
        app = Path(tmp) / "Viewer Probe.app"
        service = app / "Contents" / "XPCServices" / (WORKER_ID + ".xpc")
        host = build(app, HOST_ID, "ViewerProbe", out)
        build(service, WORKER_ID, "Documents", out, worker=True)
        entitlement = Path(tmp) / "worker.plist"
        entitlement.write_bytes(plistlib.dumps({"com.apple.security.app-sandbox": True}))
        run("/usr/bin/codesign", "--sign", "-", "--force", "--timestamp=none", "--entitlements", entitlement, service)
        run("/usr/bin/codesign", "--sign", "-", "--force", "--timestamp=none", app)
        run("/usr/bin/codesign", "--verify", "--deep", "--strict", app)
        signed = subprocess.check_output(["/usr/bin/codesign", "-d", "--entitlements", "-", "--xml", service], timeout=10)
        if plistlib.loads(signed) != {"com.apple.security.app-sandbox": True}:
            raise SystemExit("Unexpected document service entitlements")
        test = Path(tmp) / "document-input-test"
        run("xcrun", "clang++", "-std=c++23", "-Wall", "-Werror", "-I", ROOT / "apps/viewer/src",
            ROOT / "apps/viewer/tests/document_input_test.cpp", "-o", test)
        run(test, Path(tmp) / "neighbours")
        run(host, tmp)


if __name__ == "__main__":
    main()
