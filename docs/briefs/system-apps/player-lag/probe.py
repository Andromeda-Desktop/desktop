#!/usr/bin/env python3
# probe.py SOCK SECONDS BUS: mpv stats over the IPC socket plus the app loop's D-Bus response time (playing, then paused).
import json, socket, subprocess, sys, time

sock_path, seconds, bus = sys.argv[1], float(sys.argv[2]), sys.argv[3]
s = socket.socket(socket.AF_UNIX)
for _ in range(100):
    try:
        s.connect(sock_path)
        break
    except OSError:
        time.sleep(0.1)
f = s.makefile("rwb")
rid = 0


def get(name):
    global rid
    rid += 1
    f.write((json.dumps({"command": ["get_property", name], "request_id": rid}) + "\n").encode())
    f.flush()
    while True:
        msg = json.loads(f.readline())
        if msg.get("request_id") == rid:
            return msg.get("data")


def cmd(*args):
    global rid
    rid += 1
    f.write((json.dumps({"command": list(args), "request_id": rid}) + "\n").encode())
    f.flush()
    while True:
        msg = json.loads(f.readline())
        if msg.get("request_id") == rid:
            return msg


def dbus_ms(n):
    out = []
    for _ in range(n):
        t = time.perf_counter()
        subprocess.run(["busctl", f"--address={bus}", "call", "org.mpris.MediaPlayer2.andromeda.Player",
                        "/org/mpris/MediaPlayer2", "org.freedesktop.DBus.Properties", "Get", "ss",
                        "org.mpris.MediaPlayer2.Player", "Position"], capture_output=True, check=False)
        out.append((time.perf_counter() - t) * 1000)
        time.sleep(0.013)
    out.sort()
    return {"p50": round(out[len(out) // 2], 1), "p95": round(out[int(len(out) * 0.95)], 1), "max": round(out[-1], 1)}


while get("vo-configured") is not True:
    time.sleep(0.1)
time.sleep(1.0)
keys = ["frame-drop-count", "decoder-frame-drop-count", "vo-delayed-frame-count", "mistimed-frame-count"]
start = {k: get(k) or 0 for k in keys}
t0 = time.time()
playing = dbus_ms(60)
time.sleep(max(0.0, seconds - (time.time() - t0)))
end = {k: get(k) or 0 for k in keys}
res = {
    "hwdec-current": get("hwdec-current"),
    "video-codec": get("video-codec"),
    "size": f'{get("width")}x{get("height")}',
    "container-fps": get("container-fps"),
    "estimated-vf-fps": get("estimated-vf-fps"),
    "display-fps": get("display-fps"),
    "video-sync": get("video-sync"),
    "window": f'{get("osd-width")}x{get("osd-height")}',
    "seconds": round(time.time() - t0, 1),
}
res.update({k: end[k] - start[k] for k in keys})
res["dbus_ms_playing"] = playing
cmd("set_property", "pause", True)
time.sleep(0.5)
res["dbus_ms_paused"] = dbus_ms(60)
t = time.perf_counter()
cmd("seek", "5", "absolute")
cmd("set_property", "pause", False)
print(json.dumps(res))
