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
            })
            found, captured, seen = False, False, set()
            baseline = work / "baseline.png"
            baseline_color = None
            motion_time = None
            status = "not attempted"
            diagnostics = ""
            started = time.monotonic()
            try:
                until = time.monotonic() + 32
                while time.monotonic() < until:
                    result = runner.poll()
                    if result is not None:
                        print((work / "player.log").read_text(errors="replace")[-5000:], flush=True)
                        raise RuntimeError(f"Player exited before visual verification (status {result})")
                    window = request_window(helper, runner.pid)
                    if window:
                        found = True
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
                                if baseline_color is None and len(seen) == 2 and time.monotonic() - started >= 4:
                                    baseline.write_bytes(picture.read_bytes())
                                    baseline_color = color
                                if baseline_color is not None and motion_time is None:
                                    movement = subprocess.run([helper, "hover", str(runner.pid), window],
                                                              text=True, capture_output=True, timeout=5)
                                    status = movement.stderr.strip() or f"motion helper exit {movement.returncode}"
                                    if movement.returncode:
                                        raise RuntimeError("Could not move pointer over Player: " + status)
                                    motion_time = time.monotonic()
                                    time.sleep(.35)
                                    continue
                                if motion_time is not None and color == baseline_color:
                                    comparison = subprocess.run([helper, "controls", baseline, picture],
                                                                text=True, capture_output=True, timeout=5)
                                    diagnostics = comparison.stdout.strip()
                                    if comparison.returncode == 0:
                                        output.write_bytes(picture.read_bytes())
                                        print("Player controls appeared after pointer movement. " + diagnostics, flush=True)
                                        return
                                if motion_time is not None and time.monotonic() - motion_time >= 5:
                                    raise RuntimeError("Video rendered, but no verified controls after pointer motion. "
                                                       + diagnostics)
                    time.sleep(.6)
                raise RuntimeError(f"No verified video frame (app window observed: {found}; PNG received: "
                                   f"{captured}; expected colors: {sorted(seen)}; pointer input: {status}); no screenshot uploaded")
            finally:
                if runner.poll() is None:
                    runner.terminate()
                    try:
                        runner.wait(timeout=4)
                    except subprocess.TimeoutExpired:
                        runner.kill()
                        runner.wait()
