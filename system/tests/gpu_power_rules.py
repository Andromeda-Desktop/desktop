#!/usr/bin/env python3
"""Which graphics chips the udev rules let sleep: reads the two rule files as udev does, for the keys they use."""
import fnmatch
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
UNUSED = "system/data/60-andromeda-unused-gpu.rules"
POWER = "session/power/60-andromeda-power.rules"
TOKEN = re.compile(r'\s*([A-Z]+)(?:\{([^}]*)\})?\s*(==|!=|\+=|=)\s*"((?:[^"\\]|\\.)*)"\s*,?')
INTEL_PORT = {"vendor": "0x8086", "device": "0x1901"}
OTHER_PORT = {"vendor": "0x8086", "device": "0x7ab8"}


def rules(path):
    with open(os.path.join(ROOT, path), encoding="utf-8") as file:
        text = file.read().replace("\\\n", " ")
    for line in text.splitlines():
        if line.strip() and not line.startswith("#"):
            tokens = TOKEN.findall(line)
            assert "".join(TOKEN.sub("", line).split()) == "", f"{path}: not read: {line}"
            yield tokens


def matches(value, op, pattern):
    hit = value is not None and any(fnmatch.fnmatchcase(value, part) for part in pattern.split("|"))
    return hit == (op == "==")


def control(path, action, chip, port):
    """power/control of `chip` after the event."""
    chip = dict(chip)
    target = None
    for tokens in rules(path):
        labels = [value for key, _, op, value in tokens if key == "LABEL" and op == "="]
        if target is not None:
            if target not in labels:
                continue
            target = None
        read = {"ACTION": action, "SUBSYSTEM": "pci", "DRIVER": chip["driver"]}
        for key, name, op, value in tokens:
            if op not in ("==", "!="):
                continue
            if key == "ATTR":
                hit = matches(chip.get(name), op, value)
            elif key == "ATTRS":  # one parent, or the chip itself, has to match every ATTRS of the line
                pairs = [(n, v) for k, n, o, v in tokens if k == "ATTRS" and o == "=="]
                hit = any(all(matches(device.get(n), "==", v) for n, v in pairs) for device in (chip, port))
            elif key == "TEST":
                hit = ((value or name) in chip) == (op == "==")
            else:
                hit = matches(read.get(key, ""), op, value)
            if not hit:
                break
        else:
            for key, name, op, value in tokens:
                if key == "ATTR" and op == "=":
                    chip[name] = value
                elif key == "GOTO":
                    target = value
    assert target is None, f"{path}: no label {target}"
    return chip["power/control"]


def chip(vendor, driver="", boot=False, now="on"):
    return {"class": "0x030000", "vendor": vendor, "device": "0x1f99", "driver": driver,
            "boot_vga": "1" if boot else "0", "power/control": now}


CASES = [
    # what, rule file, action, chip, port, power/control after it
    ("a second chip without a driver", UNUSED, "add", chip("0x10de"), OTHER_PORT, "auto"),
    ("a second chip whose driver left", UNUSED, "unbind", chip("0x1002"), OTHER_PORT, "auto"),
    ("the chip that shows the firmware's picture", UNUSED, "add", chip("0x10de", boot=True), OTHER_PORT, "on"),
    ("the same chip after its driver left", UNUSED, "unbind", chip("0x1002", boot=True, now="auto"), OTHER_PORT, "on"),
    ("NVIDIA below the port it cannot wake behind", UNUSED, "add", chip("0x10de"), INTEL_PORT, "on"),
    ("a chip with a driver", UNUSED, "add", chip("0x1002", driver="amdgpu"), OTHER_PORT, "on"),
    ("power package: a second chip without a driver", POWER, "add", chip("0x10de"), OTHER_PORT, "auto"),
    ("power package: the firmware's picture", POWER, "add", chip("0x10de", boot=True), OTHER_PORT, "on"),
    ("power package: the same chip once its driver runs", POWER, "bind", chip("0x1002", driver="amdgpu", boot=True),
     OTHER_PORT, "auto"),
    ("power package: NVIDIA below that port", POWER, "add", chip("0x10de"), INTEL_PORT, "on"),
]

failed = 0
for what, path, action, device, port, wanted in CASES:
    got = control(path, action, device, port)
    if got != wanted:
        failed += 1
        print(f"FAIL {what}: power/control is {got}, wanted {wanted}", file=sys.stderr)
print(f"gpu_power_rules: {len(CASES) - failed} of {len(CASES)} chips as wanted")
sys.exit(failed != 0)
