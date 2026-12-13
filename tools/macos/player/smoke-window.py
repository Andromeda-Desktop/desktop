"""Run the private CI-only app and publish a window PNG only after two video colors are visible."""
from pathlib import Path
import os
import re
import subprocess
import tempfile
import time

CAPTURE = "/usr/sbin/screencapture"


def make_clip(path):
    # BT.601 limited-range 4:2:0, alternating bright green and magenta bars.
    w, h, fps = 320, 180, 12
    with path.open("wb") as video:
        video.write(f"YUV4MPEG2 W{w} H{h} F{fps}:1 Ip A1:1 C420jpeg\n".encode())
        for i in range(fps * 48):
            y, u, v = ((155, 67, 47), (101, 192, 214))[(i // (fps * 2)) % 2]
            # Gray border and a moving white square make this a recognizable test clip.
            rgb_mark = (i * 4) % (w - 56) + 12
            luma = bytearray(bytes([36]) * w * h)
            for row in range(16, h - 16):
                luma[row*w+16:row*w+w-16] = bytes([y]) * (w - 32)
            # Pattern behind the real controls: fine vertical alternating detail on the left,
            # coarse steps on the right. The center still identifies the video color.
            for row in range(144, 178):
                for col in range(12, w - 12):
                    stripe = (col // (2 if col < w // 2 else 21)) & 1
                    luma[row*w + col] = max(24, min(226, y + (42 if stripe else -42)))
            for row in range(26, 50):
                luma[row*w+rgb_mark:row*w+rgb_mark+24] = bytes([235]) * 24
            video.write(b"FRAME\n" + luma + bytes([u]) * (w*h//4) + bytes([v]) * (w*h//4))


def request_window(helper, pid):
    result = subprocess.run([helper, "window", str(pid)], capture_output=True, text=True, timeout=5)
    window = result.stdout.strip()
    return window if not result.returncode and re.fullmatch(r"[1-9][0-9]{0,9}", window) else None


def capture(binary, helper, output):
    with tempfile.TemporaryDirectory() as directory:
        work = Path(directory)
        clip = work / "Andromeda color test.y4m"
        make_clip(clip)
        picture = work / "window.png"
        with (work / "player.log").open("wb") as log:
            runner = subprocess.Popen([binary, clip], cwd=work, stdout=log, stderr=subprocess.STDOUT, env={
                **os.environ, "XDG_CONFIG_HOME": str(work / "config"), "XDG_CACHE_HOME": str(work / "cache"),
                "XDG_STATE_HOME": str(work / "state"), "XDG_DATA_HOME": str(work / "data"),
                "ANDROMEDA_CI_TRACE_MOUSE": "1",
            })
            found, captured, seen = False, False, set()
            baselines = {}
            motion_time = None
            pointer_outside = False
            trace_start = 0
            attempts = []
            status = "not attempted"
            diagnostics = ""
            started = time.monotonic()
            try:
                until = time.monotonic() + 42
                while time.monotonic() < until:
                    result = runner.poll()
                    if result is not None:
                        print((work / "player.log").read_text(errors="replace")[-5000:], flush=True)
                        raise RuntimeError(f"Player exited before visual verification (status {result})")
                    window = request_window(helper, runner.pid)
                    if window:
                        found = True
                        if not pointer_outside:
                            leave = subprocess.run([helper, "leave", str(runner.pid)], check=True,
                                                   capture_output=True, text=True, timeout=5)
                            if leave.stdout.strip() != window:
                                raise RuntimeError("The observed Player window changed before pointer setup")
                            pointer_outside = True
                            started = time.monotonic()
                        color = None
                        picture.unlink(missing_ok=True)
                        try:
                            result = subprocess.run([CAPTURE, "-x", "-o", "-l", window, str(picture)],
                                                    capture_output=True, text=True, timeout=4)
                        except subprocess.TimeoutExpired:
                            raise RuntimeError("Window capture timed out; no screenshot uploaded") from None
                        if result.returncode:
                            print(result.stderr.strip(), flush=True)
                            raise RuntimeError("The runner refused Player-window capture; no screenshot uploaded")
                        if picture.is_file() and request_window(helper, runner.pid) == window:
                            captured = True
                            color = subprocess.run([helper, "color", picture], capture_output=True,
                                                   text=True, timeout=5).stdout.strip()
                            if color in {"green", "magenta"}:
                                seen.add(color)
                                if motion_time is None and time.monotonic() - started >= 4:
                                    baseline = work / f"baseline-{color}.png"
                                    baseline.write_bytes(picture.read_bytes())
                                    baselines[color] = baseline
                        if motion_time is not None and color in baselines:
                            comparison = subprocess.run([helper, "controls", baselines[color], picture],
                                                        text=True, capture_output=True, timeout=5)
                            diagnostics = comparison.stdout.strip()
                            attempts.append(f"{color}: {diagnostics}")
                            if comparison.returncode == 0:
                                app_log = (work / "player.log").read_bytes()
                                hover_events = re.findall(rb"CI_WINDOW_POINTER (enter|move)", app_log[trace_start:])
                                if hover_events != [b"enter"]:
                                    raise RuntimeError(f"Expected a single pointer entry, got {hover_events!r}")
                                if b"CI_PLAYER_NATIVE_GLASS clear child=1 ReduceTransparency=0" not in app_log:
                                    raise RuntimeError("Controls rendered, but native glass was not active")
                                output.write_bytes(picture.read_bytes())
                                print("Actual Player: Clear Liquid Glass and controls appeared on first entry. "
                                      + diagnostics, flush=True)
                                return
                        if len(baselines) == 2:
                            if motion_time is not None and time.monotonic() - motion_time >= 6:
                                raise RuntimeError("Video rendered, but controls could not be verified: "
                                                   + "; ".join(attempts))
                            if motion_time is None:
                                trace_start = (work / "player.log").stat().st_size
                                motion_time = time.monotonic()
                                movement = subprocess.run([helper, "hover", str(runner.pid), window, "0"],
                                                          text=True, capture_output=True, timeout=5)
                                status = movement.stderr.strip() or movement.stdout.strip()
                                if movement.returncode:
                                    raise RuntimeError("Could not move pointer over Player: " + status)
                                print(f"Single pointer move: {status}", flush=True)
                                time.sleep(.3)
                                continue
                    time.sleep(.6)
                raise RuntimeError(f"No verified video frame (app window observed: {found}; PNG received: "
                                   f"{captured}; expected colors: {sorted(seen)}; pointer input: {status}); no screenshot uploaded")
            finally:
                print("Cocoa pointer trace:", flush=True)
                for line in (work / "player.log").read_text(errors="replace").splitlines():
                    if "CI_WINDOW_POINTER" in line or "CI_PLAYER_NATIVE_GLASS" in line:
                        print(line, flush=True)
                if runner.poll() is None:
                    runner.terminate()
                    try:
                        runner.wait(timeout=4)
                    except subprocess.TimeoutExpired:
                        runner.kill()
                        runner.wait()
