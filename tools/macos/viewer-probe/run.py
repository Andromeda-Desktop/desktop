"""Run the private document worker against generated fixtures, not user files."""

from pathlib import Path
import platform
import plistlib
import subprocess
import tempfile


HERE = Path(__file__).resolve().parent
HOST_ID = "dev.andromeda.ViewerProbe"
WORKER_ID = HOST_ID + ".Documents"


def run(*args):
    subprocess.run(args, check=True, timeout=90)


def build(bundle, identifier, executable, source, frameworks, worker=False):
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
    flags = [arg for framework in frameworks for arg in ("-framework", framework)]
    run("xcrun", "clang", "-arch", "arm64", "-mmacosx-version-min=26.0", "-fobjc-arc", "-Wall",
        HERE / source, "-framework", "Foundation", "-framework", "CoreGraphics", "-framework", "ImageIO",
        *flags, "-o", binary)
    return binary


def main():
    if platform.system() != "Darwin" or platform.machine() != "arm64":
        raise SystemExit("The document probe requires Apple Silicon macOS 26 or newer")
    with tempfile.TemporaryDirectory(prefix="viewer-document-") as tmp:
        app = Path(tmp) / "Viewer Probe.app"
        service = app / "Contents" / "XPCServices" / (WORKER_ID + ".xpc")
        host = build(app, HOST_ID, "ViewerProbe", "host.m", ["CoreText"])
        build(service, WORKER_ID, "Documents", "worker.m", ["PDFKit"], worker=True)
        entitlement = Path(tmp) / "worker.plist"
        entitlement.write_bytes(plistlib.dumps({"com.apple.security.app-sandbox": True}))
        run("/usr/bin/codesign", "--sign", "-", "--force", "--timestamp=none", "--entitlements", entitlement, service)
        run("/usr/bin/codesign", "--sign", "-", "--force", "--timestamp=none", app)
        run("/usr/bin/codesign", "--verify", "--deep", "--strict", app)
        signed = subprocess.check_output(["/usr/bin/codesign", "-d", "--entitlements", "-", "--xml", service], timeout=10)
        if plistlib.loads(signed) != {"com.apple.security.app-sandbox": True}:
            raise SystemExit("Unexpected document service entitlements")
        run(host)


if __name__ == "__main__":
    main()
