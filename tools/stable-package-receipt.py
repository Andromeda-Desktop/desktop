#!/usr/bin/env python3
"""Bind one common release to the exact package bytes built by check-packages."""
import hashlib
import json
import re
import sys
from pathlib import Path

# Match the inputs of the release's three gate/index jobs, including the apps.
ARTIFACTS = {
    "arch": ("*.pkg.tar.zst", "arch", "core"),
    "ubuntu": ("*.deb", "deb-26.04", "apt-26.04"),
    "debian": ("*.deb", "deb-testing", "apt-testing"),
}


def build(tag, commit, run, root):
    if not re.fullmatch(r"v[0-9][\w.+-]*", tag) or not re.fullmatch(r"[0-9a-f]{40}", commit):
        raise ValueError("invalid release tag or commit")
    if not re.fullmatch(r"[1-9][0-9]*", run):
        raise ValueError("missing check-packages run")
    systems = {}
    for system, (pattern, *dirs) in ARTIFACTS.items():
        files = {}
        for directory in dirs:
            items = sorted((Path(root) / directory).glob(pattern))
            if not items:
                raise ValueError(f"missing {directory}/{pattern}")
            for path in items:
                if not path.is_file() or path.is_symlink():
                    raise ValueError(f"not a package file: {path}")
                digest = hashlib.sha256()
                with path.open("rb") as stream:
                    for block in iter(lambda: stream.read(1024 * 1024), b""):
                        digest.update(block)
                # repo-publish uses the GitHub asset spelling for epochs on both package systems.
                name = path.name.replace(":", ".")
                record = dict(file=name, size=path.stat().st_size, sha256=digest.hexdigest())
                if files.setdefault(name, record) != record:
                    raise ValueError(f"conflicting copies of {system}/{path.name}")
        systems[system] = [files[name] for name in sorted(files)]
    return dict(schema=1, tag=tag, commit=commit, build_run=int(run), systems=systems)


def check(system, receipt, manifest):
    release = json.loads(Path(receipt).read_text())
    frozen = json.loads(Path(manifest).read_text())
    if (release["schema"] != 1 or set(release["systems"]) != set(ARTIFACTS)
            or type(release["build_run"]) is not int or release["build_run"] <= 0
            or (release["tag"], release["commit"]) != (frozen["tag"], frozen["commit"])):
        raise ValueError("receipt is not for this release and source commit")
    expected = release["systems"][system]
    actual = sorted(({k: pkg[k] for k in ("file", "size", "sha256")}
                     for pkg in frozen["packages"]), key=lambda item: item["file"])
    if not actual or actual != expected:
        raise ValueError(f"{system}: signed index differs from exact build package set")


if __name__ == "__main__":
    try:
        action, *args = sys.argv[1:]
        if action == "create":
            print(json.dumps(build(*args), sort_keys=True, indent=2))
        elif action == "check":
            check(*args)
        else:
            raise ValueError("expected create or check")
    except (KeyError, OSError, TypeError, ValueError) as exc:
        sys.exit(f"stable-package-receipt: {exc}")
