"""Shared identity and document associations for Linux packages and private bundles."""

import configparser
from pathlib import Path
import re
import tomllib

APPS = Path(__file__).resolve().parents[1] / "apps"


def require(ok, message):
    if not ok:
        raise ValueError(message)


def section(path, name):
    config = configparser.ConfigParser(interpolation=None)
    config.read_string(path.read_text())
    return config[name]


def definition(unit):
    source = APPS / unit
    app = tomllib.loads((source / "app.toml").read_text())
    app_id, exe = app["id"], app["executable"]
    require(set(app) - {"candidates"} == {"id", "executable", "documents", "components", "targets"}, "unexpected app fields")
    require(re.fullmatch(r"dev\.andromeda\.[A-Za-z][A-Za-z0-9]*", app_id) and exe == f"andromeda-{unit}", "invalid app identity")
    for other in APPS.glob("*/app.toml"):
        if other.parent != source:
            require(tomllib.loads(other.read_text())["id"] != app_id, f"duplicate app ID: {app_id}")
    require(app["documents"] == "desktop", "expected native desktop associations")
    entry = section(source / "data" / f"{app_id}.desktop", "Desktop Entry")
    documents = entry["MimeType"].rstrip(";").split(";")
    require(all(documents) and len(set(documents)) == len(documents), "missing or duplicate associations")
    require(entry["Exec"] == f"{exe} %U" and entry["Icon"] == app_id and entry.getboolean("DBusActivatable"), "desktop entry mismatch")
    return app, documents
