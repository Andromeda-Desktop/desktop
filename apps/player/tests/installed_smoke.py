"""Linux: python3 apps/player/tests/installed_smoke.py [--prefix /usr]

Run as an ordinary user on a clean host with Player installed, ffmpeg, sway,
grim and wtype. Uses a private headless Wayland output, no Andromeda or bus.
--fixtures-only tests the evidence checks, not Player or the installation.
"""
import argparse
import array
import contextlib
import hashlib
import os
from pathlib import Path
import re
import shutil
import subprocess as sp
import sys
import tempfile
import time


def ffmpeg(*args):
    return sp.check_output(["ffmpeg", "-nostdin", "-v", "error", "-threads", "1",
                            "-filter_threads", "1", *args],
                           timeout=45)


def fixtures(root):
    captions = root / "captions.srt"
    captions.write_text("1\n00:00:00,000 --> 00:00:29,500\nAndromeda smoke\n")
    tones = root / "two tones.mka"
    ffmpeg("-f", "lavfi", "-i", "sine=f=440:d=4", "-f", "lavfi", "-i", "sine=f=880:d=4",
           "-map", "0:a", "-map", "1:a", "-c:a", "pcm_s16le", tones)
    clips = []
    for pair in (("red", "blue"), ("lime", "magenta")):
        clip = root / f"{pair[0]} then {pair[1]}.mkv"
        stream = (f"color={pair[0]}:s=320x180:r=10:d=30,"
                  f"drawbox=w=iw:h=ih:c={pair[1]}:t=fill:enable='gte(mod(t,2),1)'")
        ffmpeg("-f", "lavfi", "-i", stream, "-i", captions, "-map", "0:v", "-map", "1:s",
               "-c:v", "ffv1", "-threads", "1", "-c:s", "srt", clip)
        clips.append((clip, pair))
    return clips, tones


def color(ppm):
    match = re.match(rb"P6\s+32\s+32\s+255\s", ppm)
    if not match or len(ppm) - match.end() != 32 * 32 * 3:
        raise ValueError("missing or malformed 32x32 RGB capture")
    data = ppm[match.end():]
    red, green, blue = (sum(data[i::3]) / 1024 for i in range(3))
    if red > 175 and green < 80 and blue < 80:
        return "red"
    if red < 80 and green < 80 and blue > 175:
        return "blue"
    if red < 80 and green > 175 and blue < 80:
        return "lime"
    if red > 175 and green < 80 and blue > 175:
        return "magenta"
    return None


def progressing(samples, pair):
    transitions = []
    for sample in samples:
        if sample in pair and (not transitions or sample != transitions[-1]):
            transitions.append(sample)
    return len(transitions) >= 3


def tone(path, track=0):
    raw = ffmpeg("-i", path, "-map", f"0:a:{track}", "-t", "2", "-ac", "1",
                 "-ar", "16000", "-f", "s16le", "-")
    samples = array.array("h", raw)
    if sys.byteorder != "little":
        samples.byteswap()
    if len(samples) < 16000 or max(samples) < 100:
        raise ValueError("short or silent audio")
    return sum(a <= 0 < b for a, b in zip(samples, samples[1:])) * 16000 / len(samples)


def fixture_check(clips, tones):
    for index, (clip, pair) in enumerate(clips):
        samples = []
        for when in ("0.3", "1.3", "2.3"):
            ppm = ffmpeg("-ss", when, "-i", clip, "-frames:v", "1", "-vf", "crop=32:32",
                         "-f", "image2pipe", "-vcodec", "ppm", "-")
            samples.append(color(ppm))
        if not progressing(samples, pair) or b"Andromeda smoke" not in ffmpeg(
                "-i", clip, "-map", "0:s:0", "-f", "srt", "-"):
            raise ValueError(f"invalid fixture {clip}: {samples}")
        stale = clips[1 - index][1] * 2
        blank = color(b"P6\n32 32\n255\n" + bytes(32 * 32 * 3))
        for bad in ([blank] * 3, samples[:1] * 3, samples[:2], stale):
            if progressing(bad, pair):
                raise ValueError(f"accepted blank, frozen, incomplete or stale playback: {bad}")
    for track, hz in enumerate((440, 880)):
        if abs(tone(tones, track) - hz) > 4:
            raise ValueError(f"bad audio fixture: track {track + 1}")
    print("PASS fixtures and negative frame controls only; Player NOT RUN")


def wait_for(process, description, predicate, timeout=10):
    end = time.monotonic() + timeout
    while time.monotonic() < end:
        if process.poll() is not None:
            raise RuntimeError(f"{process.args[0]} exited {process.returncode} before {description}")
        if predicate():
            return
        time.sleep(0.12)
    raise RuntimeError(f"timeout: {description}")


@contextlib.contextmanager
def child(args, env, root, logfile):
    with logfile.open("wb") as output, sp.Popen(args, env=env, cwd=root, stdout=output,
                                                stderr=sp.STDOUT) as proc:
        try:
            yield proc
        except Exception:
            print(logfile.read_text(errors="replace")[-2000:], file=sys.stderr)
            raise
        finally:
            if proc.poll() is None:
                proc.terminate()
                try:
                    proc.wait(timeout=3)
                except sp.TimeoutExpired:
                    proc.kill()


def check_module(proc, prefix):
    maps = Path(f"/proc/{proc.pid}/maps").read_text().splitlines()
    modules = {Path(line.split(maxsplit=5)[5]) for line in maps if line.endswith("/libandromeda-player.so")}
    module = (prefix / "lib/andromeda/libandromeda-player.so").resolve()
    if modules != {module}:
        raise RuntimeError(f"expected {module}, found {modules}")
    print(f"{module} sha256={hashlib.sha256(module.read_bytes()).hexdigest()}")


def exercise(player, root, clips, tones):
    env = dict(HOME=str(root), XDG_RUNTIME_DIR=str(root), PATH=os.environ["PATH"], LANG="C.UTF-8",
               DBUS_SESSION_BUS_ADDRESS=f"unix:path={root}/absent",
               DBUS_SYSTEM_BUS_ADDRESS=f"unix:path={root}/absent", ANDROMEDA_LOG_LEVEL="debug")
    config = root / "sway.conf"
    config.write_text("xwayland disable\noutput * mode 1280x720\ndefault_border none\n")
    headless = dict(env, WLR_BACKENDS="headless", WLR_HEADLESS_OUTPUTS="1",
                    WLR_RENDERER="pixman", WLR_LIBINPUT_NO_DEVICES="1")
    with child(["sway", "-c", config], headless, root, root / "sway.log") as sway, \
            contextlib.ExitStack() as held:
        wait_for(sway, "private Wayland output",
                 lambda: any(p.is_socket() for p in root.glob("wayland-*")) and
                 any(p.is_socket() for p in root.glob("sway-ipc.*.sock")))
        env["WAYLAND_DISPLAY"] = next(p.name for p in root.glob("wayland-*") if p.is_socket())
        env["SWAYSOCK"] = str(next(root.glob("sway-ipc.*.sock")))
        # The seat has a keyboard only while a virtual one exists; a key sent with a new one beats the client's bind.
        held.enter_context(child(["wtype", "-s", "3600000"], env, root, root / "keyboard.log"))

        def command(*args):
            return sp.check_output(args, env=env, cwd=root, timeout=5)

        log = root / "player.log"

        @contextlib.contextmanager
        def launch(media, options):
            session = dict(env, ANDROMEDA_PLAYER_MPV_OPTIONS=options)
            with child([player, media.as_uri()], session, root, log) as proc:
                wait_for(proc, "Player window", lambda: b'"app_id": "dev.andromeda.Player"' in
                         command("swaymsg", "-t", "get_tree"))
                yield proc
                check_module(proc, player.parent.parent)
                command("swaymsg", '[app_id="^dev[.]andromeda[.]Player$"] kill')
                if proc.wait(timeout=6) != 0:
                    raise RuntimeError("Player did not close cleanly")

        for clip, pair in clips:
            with launch(clip, "ao=null,sid=no") as proc:
                samples = []

                def advancing():
                    samples.append(color(command("grim", "-g", "624,344 32x32", "-t", "ppm", "-")))
                    return progressing(samples, pair)

                wait_for(proc, f"visible alternating {pair} frames", advancing, timeout=18)
                wait_for(proc, "Player keyboard", lambda: b"keyboard: bound" in log.read_bytes())
                for state in ("1", "off"):
                    offset = log.stat().st_size
                    command("wtype", "-k", "c")
                    wait_for(proc, f"subtitles {state}",
                             lambda: f"subtitles {state}".encode() in log.read_bytes()[offset:])
            print(f"PASS {clip.name}: visible playback, subtitles selected/off, clean close")

        for aid, hz in ((1, 440), (2, 880)):
            wav = root / f"{aid}.wav"
            with launch(tones, f"ao=pcm,ao-pcm-file={wav},aid={aid},audio-format=s16") as proc:
                wait_for(proc, f"PCM output for track {aid}",
                         lambda: wav.exists() and wav.stat().st_size > 200000)
            observed = tone(wav)
            if abs(observed - hz) > 4:
                raise ValueError(f"track {aid}: expected {hz} Hz, got {observed:.1f}")
            print(f"PASS audio track {aid}: {observed:.1f} Hz PCM, clean close")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--prefix", type=Path, default=Path("/usr"))
    parser.add_argument("--fixtures-only", action="store_true")
    args = parser.parse_args()
    prefix = args.prefix.resolve()
    player = prefix / "bin/andromeda-player"
    if not args.fixtures_only:
        desktop = prefix / "share/applications/dev.andromeda.Player.desktop"
        module = prefix / "lib/andromeda/libandromeda-player.so"
        if not all(p.is_file() for p in (player, module, desktop)) or not os.access(player, os.X_OK):
            raise FileNotFoundError(f"Player executable, library and desktop entry required under {prefix}")
        if "Exec=andromeda-player %U" not in desktop.read_text().splitlines():
            raise ValueError("unexpected installed Player entry point")
        for tool in ("sway", "swaymsg", "grim", "wtype"):
            if not shutil.which(tool):
                raise FileNotFoundError(tool)
        print(f"{player} sha256={hashlib.sha256(player.read_bytes()).hexdigest()}", flush=True)
    with tempfile.TemporaryDirectory(prefix="player-smoke-") as tmp:
        root = Path(tmp).resolve()
        clips, tones = fixtures(root)
        if args.fixtures_only:
            fixture_check(clips, tones)
        else:
            exercise(player, root, clips, tones)
            print("PASS installed Player on headless Sway; hardware and performance NOT TESTED")


if __name__ == "__main__":
    try:
        main()
    except FileNotFoundError as exc:
        sys.exit(f"NOT RUN: {exc}")
    except (OSError, RuntimeError, ValueError, sp.SubprocessError) as exc:
        sys.exit(f"FAIL: {exc}")
