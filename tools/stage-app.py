"""Resolve and check the native Linux app package. No manifest reader ships in the app."""

import argparse
import configparser
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import tomllib

APPS = Path(__file__).resolve().parents[1] / "apps"
NATIVE = {"player": ["mpv"]}
LAZY = {"mpv": "libmpv.so.2"}


def require(ok, message):
    if not ok:
        raise ValueError(message)


def section(path, name):
    config = configparser.ConfigParser(interpolation=None)
    config.read_string(path.read_text())
    return config[name]


def resolve(unit, abi, package, build):
    require(unit in NATIVE, f"unsupported native app: {unit}")
    source = APPS / unit
    root = APPS.parent
    distribution = {f"andromeda-{unit}-git": "arch", f"andromeda-{unit}": "deb"}[package]
    revision_file = root / "compositor/REVISION"
    revision = (revision_file.read_text().strip() if revision_file.exists() else
                subprocess.check_output(["git", "rev-parse", "HEAD"], cwd=root, text=True).strip())
    require(revision, "missing source revision")
    dependencies = json.loads((build / "meson-info/intro-dependencies.json").read_text())
    versions = {d["name"]: d["version"] for d in dependencies if d["name"] in NATIVE[unit]}
    require(all(versions.get(c) for c in NATIVE[unit]), "missing component build metadata")
    app = tomllib.loads((source / "app.toml").read_text())
    app_id, exe = app["id"], app["executable"]
    require(set(app) == {"id", "executable", "documents", "components", "targets"}, "unexpected app fields")
    require(app["targets"] == ["linux-native"] and app["components"] == NATIVE[unit], "unsupported target or components")
    require(re.fullmatch(r"dev\.andromeda\.[A-Za-z][A-Za-z0-9]*", app_id) and exe == f"andromeda-{unit}", "invalid app identity")
    for other in APPS.glob("*/app.toml"):
        if other.parent != source:
            require(tomllib.loads(other.read_text())["id"] != app_id, f"duplicate app ID: {app_id}")
    require(app["documents"] == "desktop", "expected native desktop associations")
    entry = section(source / "data" / f"{app_id}.desktop", "Desktop Entry")
    documents = entry["MimeType"].rstrip(";").split(";")
    require(all(documents) and len(set(documents)) == len(documents), "missing or duplicate associations")
    require(entry["Exec"] == f"{exe} %U" and entry["Icon"] == app_id and entry.getboolean("DBusActivatable"), "desktop entry mismatch")
    require(re.fullmatch(r"[0-9a-f]{16}", abi), "invalid libdesk ABI")
    return {
        "unit": unit, "id": app_id, "target": "linux-native", "libdesk_abi": abi,
        "architecture": "x86_64", "distribution": distribution, "revision": revision,
        "documents": documents, "components": versions,
        "lazy": [LAZY[c] for c in app["components"]],
        "files": {
            "direct": f"usr/bin/{exe}",
            "module": f"usr/lib/andromeda/lib{exe}.so",
            "desktop": f"usr/share/applications/{app_id}.desktop",
            "service": f"usr/share/dbus-1/services/{app_id}.service",
            "icon": f"usr/share/icons/hicolor/scalable/apps/{app_id}.svg",
            "translation": f"usr/share/andromeda/translations/{unit}/en.json",
        },
    }


def inspect_elf(path, needed, entry_defined):
    report = subprocess.check_output(["readelf", "-Whd", "--dyn-syms", path], env={**os.environ, "LC_ALL": "C"}, text=True)
    require(re.search(r"Machine:\s+Advanced Micro Devices X86-64", report), f"unexpected architecture: {path}")
    libraries = re.findall(r"\(NEEDED\).*?\[(.*?)\]", report)
    require(needed in libraries and "[/usr/lib/andromeda]" in report, f"missing {needed} or runtime path: {path}")
    symbols = [line for line in report.splitlines() if line.endswith(" desk_app_main")]
    require(len(symbols) == 1 and (" UND " not in symbols[0]) == entry_defined, f"invalid module entry: {path}")
    return libraries


def verify(plan, stage):
    paths = {role: stage / name for role, name in plan["files"].items()}
    actual = set()
    for path in stage.rglob("*"):
        require(not path.is_symlink(), f"unexpected symlink: {path}")
        if not path.is_dir():
            require(path.is_file() and path.stat().st_size, f"invalid staged file: {path}")
            actual.add(path)
    diff = actual.symmetric_difference(paths.values())
    require(not diff, f"unexpected or missing files: {diff}")
    source = APPS / plan["unit"] / "data" / paths["desktop"].name
    require(paths["desktop"].read_bytes() == source.read_bytes(), "desktop associations changed")
    service = section(paths["service"], "D-BUS Service")
    require(service["Name"] == plan["id"] and service["Exec"] == f'/{plan["files"]["direct"]} --gapplication-service', "invalid activation")
    require(os.access(paths["direct"], os.X_OK), "launcher is not executable")
    direct = inspect_elf(paths["direct"], paths["module"].name, False)
    module = inspect_elf(paths["module"], "libandromeda-desk.so", True)
    binary = paths["module"].read_bytes()
    for name in plan["lazy"]:
        require(name not in direct + module and name.encode() + b"\0" in binary, f"expected lazy load of {name}")
    return {"direct": direct, "module": module}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("unit")
    parser.add_argument("build", type=Path)
    parser.add_argument("stage", type=Path)
    parser.add_argument("abi")
    parser.add_argument("package")
    args = parser.parse_args()
    plan = resolve(args.unit, args.abi, args.package, args.build)
    require(args.stage.is_absolute() and not args.stage.is_symlink() and not any(args.stage.iterdir()), "expected empty package root")
    record = args.build / "app-plan"
    record.mkdir(exist_ok=True)
    for filename in ("needed.json", "lazy-sonames.txt"):
        (record / filename).unlink(missing_ok=True)
    (record / "plan.json").write_text(json.dumps(plan, indent=2) + "\n")
    subprocess.run(["meson", "install", "--no-rebuild", "-C", args.build, "--destdir", args.stage, "--skip-subprojects"], check=True)
    libraries = verify(plan, args.stage)
    (record / "needed.json").write_text(json.dumps(libraries, indent=2) + "\n")
    (record / "lazy-sonames.txt").write_text("".join(name + "\n" for name in plan["lazy"]))


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError, KeyError, configparser.Error, subprocess.CalledProcessError) as error:
        sys.exit(f"stage-app: {error}")
