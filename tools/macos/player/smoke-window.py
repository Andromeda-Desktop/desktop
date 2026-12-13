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
        for i in range(fps * 80):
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


def make_media(work):
    source = work / "Andromeda color test.y4m"
    make_clip(source)
    # Keep subtitle fixtures out of the screenshot until the user chooses a track.
    for name in ("English", "Nepali"):
        (work / f"{name}.srt").write_text(f"1\n00:00:00,500 --> 00:01:19,000\n{name} test subtitle\n")
    clip = work / "Andromeda tracks test.mkv"
    subprocess.run([
        "ffmpeg", "-nostdin", "-hide_banner", "-loglevel", "error", "-y", "-i", source,
        "-f", "lavfi", "-i", "sine=frequency=440:duration=80",
        "-f", "lavfi", "-i", "sine=frequency=880:duration=80",
        "-i", work / "English.srt", "-i", work / "Nepali.srt",
        "-map", "0:v", "-map", "1:a", "-map", "2:a", "-map", "3:s", "-map", "4:s",
        "-c:v", "ffv1", "-threads", "2", "-c:a", "pcm_s16le", "-c:s", "srt",
        "-metadata:s:a:0", "title=Main", "-metadata:s:a:1", "title=Commentary",
        "-metadata:s:s:0", "title=English", "-metadata:s:s:1", "title=Nepali",
        "-disposition:a:0", "default", "-disposition:a:1", "0",
        "-disposition:s:0", "0", "-disposition:s:1", "0", clip,
    ], check=True, timeout=65)
    return clip


def ux_test(runner, helper, work, baselines):
    log = work / "player.log"
    before = log.read_text(errors="replace")
    previous = len(before)
    shots = work / "ux.png"
    media_re = re.compile(r"CI_UX_MEDIA paused=(\d) t=([0-9.]+) duration=([0-9.]+) audio=(\d+) subtitle=(\d+)")

    def events():
        return log.read_text(errors="replace")

    def latest():
        rows = media_re.findall(events())
        if not rows:
            return None
        p, t, d, a, s = rows[-1]
        return int(p), float(t), float(d), int(a), int(s)

    def require_live():
        rc = runner.poll()
        if rc is not None:
            raise RuntimeError(f"Player exited during interaction testing ({rc})")

    def until(name, test, timeout=5):
        end = time.monotonic() + timeout
        while time.monotonic() < end:
            require_live()
            data = test()
            if data:
                print(f"PASS UX {name}: {data}", flush=True)
                return data
            time.sleep(.12)
        raise RuntimeError(f"UX {name} timed out; latest media={latest()}; log tail={events()[-1200:]}")

    def compare(kind):
        window = request_window(helper, runner.pid)
        if not window:
            return False
        shots.unlink(missing_ok=True)
        subprocess.run([CAPTURE, "-x", "-o", "-l", window, shots],
                       check=True, capture_output=True, timeout=5)
        if not shots.is_file() or request_window(helper, runner.pid) != window:
            return False
        color = subprocess.run([helper, "color", shots], capture_output=True, text=True, timeout=5).stdout.strip()
        if color not in baselines:
            return False
        check = subprocess.run([helper, kind, baselines[color], shots], capture_output=True, text=True, timeout=5)
        return check.stdout.strip() if check.returncode == 0 else False

    def pointer(action, *coords):
        window = request_window(helper, runner.pid)
        if not window:
            raise RuntimeError(f"UX {action}: owned Player window not found")
        result = subprocess.run([helper, action, str(runner.pid), window, *map(str, coords)],
                                capture_output=True, text=True, timeout=5)
        if result.returncode:
            raise RuntimeError(f"UX {action} {coords} refused ({result.returncode}): {result.stderr.strip()}")

    def key(*keys):
        for code in keys:
            subprocess.run([helper, "key", str(runner.pid), str(code)], check=True, timeout=5)
            time.sleep(.10)

    until("auto-hide while playing (glass and controls visually disappear)",
          lambda: "CI_UX_GLASS visible=0" in events()[previous:] and compare("hidden"), 5)
    hidden_position = latest()
    assert hidden_position is not None, "No playback position at auto-hide"
    time.sleep(5.2)
    pointer("leave")
    first = len(events())
    pointer("hover", 0)
    until("reveal after one re-entry",
          lambda: re.findall(r"CI_WINDOW_POINTER (enter|move)", events()[first:]) == ["enter"] and compare("controls"), 4)
    phase = latest()
    assert phase and phase[1] - hidden_position[1] >= 4.5, phase
    assert "CI_UX_REVEAL_FRAME fresh=1" in events()[first:], "No foreground repaint on reveal"
    checked = subprocess.run([helper, "progress", shots, str(phase[1] / phase[2]), str(int(phase[1]))],
                             capture_output=True, text=True, timeout=8)
    print("Reveal pixels:", checked.stdout.strip(), flush=True)
    if checked.returncode:
        raise RuntimeError("First visible glass frame did not show current elapsed time and seek position")
    print("PASS UX first visible frame after auto-hide shows current time and seek position", flush=True)

    mark = len(events())
    pointer("at", .189, .919)
    # A real tooltip may appear over the screenshot. Check the actual hide-timer decision
    # and the native material's effective visibility rather than counting tooltip pixels.
    until("controls stay visible under the pointer past hide delay",
          lambda: re.search(r"CI_UX_HOLD menu=0 pointer=1", events()[mark:])
                  and "CI_UX_GLASS visible=0" not in events()[mark:], 4)
    pointer("click", .189, .919)
    paused = until("Play/Pause button pauses libmpv", lambda: (s if (s := latest()) and s[0] == 1 else False))
    mark = len(events())
    pointer("at", .5, .45)
    time.sleep(2.65)
    assert (state := latest()) and state[0] and abs(state[1] - paused[1]) < 1.0, state
    assert "CI_UX_GLASS visible=0" not in events()[mark:], "Controls hid while paused"
    print("PASS UX paused controls stay visible away from the bar", flush=True)

    pointer("drag", .30, .873, .66, .873)
    until("scrubbing changes the paused playback position",
          lambda: (s if (s := latest()) and s[0] and 0.65 < s[1]/s[2] < 0.80 and s[1] - paused[1] > 10 else False))
    pointer("click", .189, .919)
    until("Play/Pause resumes playback", lambda: (s if (s := latest()) and s[0] == 0 else False))

    def tracks_open():
        start = len(events())
        pointer("click", .682, .919)
        until("Tracks button opens its menu", lambda: "CI_UX_TRACKS shown=1" in events()[start:])
        time.sleep(.23)

    tracks_open()
    pointer("at", .39, .44)
    freeze = len(events())
    until("Tracks keeps controls up past hide delay while playing",
          lambda: "CI_UX_HOLD menu=1" in events()[freeze:]
                  and "CI_UX_GLASS visible=0" not in events()[freeze:], 4)
    # Home selects Off, then two Down events select the second subtitle. End selects Commentary (last row).
    before_tracks = latest()
    assert before_tracks[3] == 1 and before_tracks[4] != 2, before_tracks
    key(115, 125, 125, 36)
    until("Tracks menu switches subtitle track", lambda: (s if (s := latest()) and s[4] == 2 else False))
    tracks_open()
    key(119, 36)
    until("Tracks menu switches audio track", lambda: (s if (s := latest()) and s[3] == 2 else False))
    tracks_open()
    key(53)
    mark = len(events())
    pointer("click", .844, .919)
    # The window style bit can change before AppKit is ready for the next transition.
    until("fullscreen button finishes entering native fullscreen",
          lambda: "CI_UX_FULLSCREEN_FINISHED active=1" in events()[mark:], 10)
    mark = len(events())
    key(53)
    until("Escape finishes exiting native fullscreen",
          lambda: "CI_UX_FULLSCREEN_FINISHED active=0" in events()[mark:], 10)


def request_window(helper, pid):
    result = subprocess.run([helper, "window", str(pid)], capture_output=True, text=True, timeout=5)
    window = result.stdout.strip()
    return window if not result.returncode and re.fullmatch(r"[1-9][0-9]{0,9}", window) else None


def capture(binary, helper, output):
    with tempfile.TemporaryDirectory() as directory:
        work = Path(directory)
        clip = make_media(work)
        picture = work / "window.png"
        with (work / "player.log").open("wb") as log:
            runner = subprocess.Popen([binary, clip], cwd=work, stdout=log, stderr=subprocess.STDOUT, env={
                **os.environ, "XDG_CONFIG_HOME": str(work / "config"), "XDG_CACHE_HOME": str(work / "cache"),
                "XDG_STATE_HOME": str(work / "state"), "XDG_DATA_HOME": str(work / "data"),
                "ANDROMEDA_CI_TRACE_MOUSE": "1",
                "ANDROMEDA_CI_PLAYER_UX": "1",
                "MPV_HOME": str(work / "mpv"),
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
                                hero = picture.read_bytes()
                                print("Actual Player: Clear Liquid Glass and controls appeared on first entry. "
                                      + diagnostics, flush=True)
                                ux_test(runner, helper, work, baselines)
                                output.write_bytes(hero)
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
                    if "CI_WINDOW_POINTER" in line or "CI_PLAYER_NATIVE_GLASS" in line or ("CI_UX_" in line and "CI_UX_MEDIA" not in line):
                        print(line, flush=True)
                if runner.poll() is None:
                    runner.terminate()
                    try:
                        runner.wait(timeout=4)
                    except subprocess.TimeoutExpired:
                        runner.kill()
                        runner.wait()
