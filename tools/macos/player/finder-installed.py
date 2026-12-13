"""CI-only, local LaunchServices document opens against a staged Player app."""

from pathlib import Path
import argparse
import hashlib
import json
import plistlib
import runpy
import shutil
import subprocess
import sys
import time


HERE = Path(__file__).resolve().parent
TOOLS = HERE.parents[1]
CHECK = runpy.run_path(str(HERE / "check-link.py"))


def run(*args, timeout=60):
    return subprocess.run(args, check=True, text=True, capture_output=True, timeout=timeout).stdout.strip()


def wait(label, predicate, timeout=24):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        if value := predicate():
            return value
        time.sleep(.23)
    raise RuntimeError(f"{label} timed out")


def main(launcher, work, evidence, helper):
    prefix = CHECK["prefix"]
    work.mkdir()
    source_lock = HERE / "ci-inputs.json"
    source_hash = hashlib.sha256(source_lock.read_bytes()).hexdigest()
    closed_graph = CHECK["check"](launcher)
    notice = "CI-ONLY-PROVENANCE.txt"
    (prefix / "share/licenses" / notice).write_text(
        f"Private CI fixture only; not an approved distribution inventory or license notice.\n"
        f"Source archives: tools/macos/player/ci-inputs.json (SHA-256 {source_hash}).\n")
    inventory = {n: {"sha256": hashlib.sha256((prefix / "lib" / n).read_bytes()).hexdigest(),
                     "source": f"ci-inputs.json sha256:{source_hash}", "notice": notice}
                 for n in closed_graph}
    lock = work / "ci-inventory.json"
    lock.write_text(json.dumps(inventory, indent=2) + "\n")
    stage = work / "stage"
    stage.mkdir()
    run(sys.executable, TOOLS / "stage-macos.py", launcher, prefix, lock, stage, timeout=150)
    installed = work / "Applications"
    installed.mkdir()
    app = installed / "Andromeda Player.app"
    run("/usr/bin/ditto", stage / app.name, app)
    shutil.rmtree(stage)
    # LSEnvironment applies to LaunchServices launches, not to the runner shell.
    late = work / "Late during quit.mp4"
    plist = app / "Contents/Info.plist"
    config = plistlib.loads(plist.read_bytes())
    config.setdefault("LSEnvironment", {})["ANDROMEDA_CI_FINDER_LATE_DOCUMENT"] = str(late)
    plist.write_bytes(plistlib.dumps(config, sort_keys=False))
    # Local ad-hoc signing permits arm64 execution after install-name rewriting.
    # This uses no identity and is not distribution signing or notarization.
    for dylib in sorted((app / "Contents/Frameworks").glob("*.dylib")):
        run("/usr/bin/codesign", "--force", "--sign", "-", "--timestamp=none", dylib)
    run("/usr/bin/codesign", "--force", "--sign", "-", "--timestamp=none", app)
    run("/usr/bin/codesign", "--verify", "--deep", "--strict", app)
    # Hide the dependency prefix after staging so local CI paths can't cover up missing bundle files.
    hidden = prefix.with_name(prefix.name + ".finder-hidden")
    prefix.rename(hidden)
    try:
        stdout = work / "player.stdout"
        stderr = work / "player.stderr"
        driver_source = work / "workspace.swift"
        driver_source.write_text("""
import AppKit
import Foundation
let a = CommandLine.arguments
guard a.count == 3 else { exit(2) }
let path = URL(fileURLWithPath: a[2]).resolvingSymlinksInPath().path
let running = NSWorkspace.shared.runningApplications.filter {
    $0.bundleURL?.resolvingSymlinksInPath().path == path
}
if a[1] == "quit" {
    guard running.count == 1, let app = running.first, app.terminate() else { exit(3) }
} else {
    for app in running { print(app.processIdentifier) }
}
""")
        driver = work / "workspace"
        run("xcrun", "swiftc", driver_source, "-o", driver)
        green = work / "Cold Green – local.mp4"
        magenta = work / "Warm Magenta – local.mp4"
        for media, color, hz in ((green, "0x00ED30", "440"), (magenta, "0xE800DD", "880")):
            run("ffmpeg", "-nostdin", "-v", "error", "-y", "-f", "lavfi", "-i",
                f"color=c={color}:s=320x180:r=24:d=40", "-f", "lavfi", "-i",
                f"sine=frequency={hz}:duration=40", "-c:v", "h264_videotoolbox",
                "-allow_sw", "1", "-c:a", "aac", "-shortest", media)
        shutil.copy2(green, late)
        executable = app / "Contents/MacOS/andromeda-player"
        print(f"Installed executable SHA-256: {hashlib.sha256(executable.read_bytes()).hexdigest()}", flush=True)
        print(f"Staged and relocated {len(inventory)} checked dylibs; build prefix hidden", flush=True)
        shot = work / "probe.png"

        def pids():
            return run(driver, "pids", app, timeout=5).splitlines()

        def pixel():
            active = pids()
            if len(active) != 1:
                return None
            try:
                window = run(helper, "window", active[0], timeout=5)
                shot.unlink(missing_ok=True)
                run("/usr/sbin/screencapture", "-x", "-o", "-l", window, shot, timeout=5)
                if run(helper, "window", active[0], timeout=5) != window:
                    return None
                return active[0], run(helper, "color", shot, timeout=5)
            except (subprocess.CalledProcessError, subprocess.TimeoutExpired):
                return None

        def open_media(path, fresh):
            args = ["/usr/bin/open", "-a", app]
            if fresh:
                args.extend(["--stdout", stdout, "--stderr", stderr])
            run(*args, path, timeout=12)

        def observed(name, color, expected_pid=None):
            def match():
                v = pixel()
                return v if v and v[1] == color and (expected_pid is None or v[0] == expected_pid) else None
            result = wait(name, match)
            shutil.copy2(shot, evidence / f"finder-{name}.png")
            print(f"PASS {name}: pid={result[0]} rendered={result[1]}", flush=True)
            return result[0]

        def markers():
            if not stderr.exists():
                return []
            return [line for line in stderr.read_text(errors="replace").splitlines()
                    if line.startswith("CI_FINDER_")]

        accepted = "CI_FINDER_REPLY accepted"
        try:
            assert not pids(), "Installed app must not already be running"
            open_media(green, fresh=True)
            pid = observed("cold", "green")
            wait("cold document accepted", lambda: markers() == [accepted])
            open_media(magenta, fresh=False)
            observed("warm-same-process", "magenta", pid)
            wait("warm document accepted", lambda: markers() == [accepted] * 2)
            open_media(magenta, fresh=False)
            wait("same file accepted again", lambda: markers() == [accepted] * 3)
            observed("same-file-repeat", "magenta", pid)

            run(driver, "quit", app)
            wait("native quit", lambda: not pids())
            expected = [accepted] * 3 + ["CI_FINDER_QUIT_PROBE", "CI_FINDER_REPLY rejected"]
            if markers() != expected:
                raise RuntimeError(f"unexpected document replies through quit: {markers()!r}")
            print("PASS native quit: late delegate callback rejected and process exited", flush=True)
            shutil.copy2(stderr, evidence / "first-process.stderr.txt")
            open_media(green, fresh=True)
            if observed("after-quit", "green") == pid:
                raise RuntimeError("reopen unexpectedly reused the original process ID")
        finally:
            if len(pids()) == 1:
                run(driver, "quit", app)
            for stream in (stdout, stderr):
                if stream.exists():
                    shutil.copy2(stream, evidence / (stream.name + ".txt"))
    finally:
        hidden.rename(prefix)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("launcher", "work", "evidence", "helper"):
        parser.add_argument(name, type=Path)
    args = parser.parse_args()
    main(args.launcher, args.work, args.evidence, args.helper)
