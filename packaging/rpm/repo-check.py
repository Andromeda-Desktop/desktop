#!/usr/bin/env python3
"""Checks RPM repository metadata (repodata/repomd.xml -> primary XML) for unmet andromeda* dependencies
and lists older versions beyond --older N.
  packaging/rpm/repo-check.py REPO_DIR
  packaging/rpm/repo-check.py REPO_DIR --older N
Requires rpm Python bindings (python3-rpm) or rpmdev-vercmp for exact RPM EVR comparisons."""

import functools
import gzip
import lzma
import os
import subprocess
import sys
import xml.etree.ElementTree as ET

COMMON_NS = "http://linux.duke.edu/metadata/common"
RPM_NS = "http://linux.duke.edu/metadata/rpm"
REPO_NS = "http://linux.duke.edu/metadata/repo"

try:
    import rpm as _rpm
except ImportError:
    _rpm = None


def evr_cmp(a, b):
    if a == b:
        return 0
    if _rpm is not None:
        return _rpm.labelCompare(a, b)
    fmt = lambda e: f"{e[0] or '0'}:{e[1]}-{e[2]}"
    res = subprocess.run(["rpmdev-vercmp", fmt(a), fmt(b)], capture_output=True, text=True)
    if res.returncode == 0:
        return 0
    if res.returncode == 11:
        return 1
    if res.returncode == 12:
        return -1
    raise RuntimeError(f"rpmdev-vercmp failed ({res.returncode}): {res.stderr.strip()}")


def satisfies(have, op, want):
    if not op:
        return True
    c = evr_cmp(have, want)
    return {"EQ": c == 0, "GE": c >= 0, "LE": c <= 0, "GT": c > 0, "LT": c < 0}[op]


def open_metadata(path):
    if path.endswith(".gz"):
        return gzip.open(path, "rb")
    if path.endswith(".xz"):
        return lzma.open(path, "rb")
    if path.endswith(".zst"):
        data = subprocess.run(["zstd", "-dc", path], capture_output=True, check=True).stdout
        import io
        return io.BytesIO(data)
    return open(path, "rb")


def load_packages(repo_dir):
    repomd = ET.parse(os.path.join(repo_dir, "repodata", "repomd.xml")).getroot()
    href = None
    for data in repomd.findall(f"{{{REPO_NS}}}data"):
        if data.get("type") == "primary":
            href = data.find(f"{{{REPO_NS}}}location").get("href")
            break
    if not href:
        raise RuntimeError("repomd.xml has no primary metadata entry")
    with open_metadata(os.path.join(repo_dir, href)) as fh:
        root = ET.parse(fh).getroot()
    packages = []
    for pkg in root.findall(f"{{{COMMON_NS}}}package"):
        name = pkg.findtext(f"{{{COMMON_NS}}}name")
        arch = pkg.findtext(f"{{{COMMON_NS}}}arch")
        ver_el = pkg.find(f"{{{COMMON_NS}}}version")
        evr = (ver_el.get("epoch", "0"), ver_el.get("ver", "0"), ver_el.get("rel", "0"))
        location = pkg.find(f"{{{COMMON_NS}}}location").get("href")
        fmt = pkg.find(f"{{{COMMON_NS}}}format")
        provides = []
        for entry in fmt.findall(f"{{{RPM_NS}}}provides/{{{RPM_NS}}}entry"):
            pevr = (entry.get("epoch", "0"), entry.get("ver", ""), entry.get("rel", "")) if entry.get("ver") else None
            provides.append((entry.get("name"), pevr))
        requires = []
        for entry in fmt.findall(f"{{{RPM_NS}}}requires/{{{RPM_NS}}}entry"):
            op = entry.get("flags")
            revr = (entry.get("epoch", "0"), entry.get("ver", "0"), entry.get("rel", "0")) if op else None
            requires.append((entry.get("name"), op, revr))
        conflicts = []
        for entry in fmt.findall(f"{{{RPM_NS}}}conflicts/{{{RPM_NS}}}entry"):
            op = entry.get("flags")
            cevr = (entry.get("epoch", "0"), entry.get("ver", "0"), entry.get("rel", "0")) if op else None
            conflicts.append((entry.get("name"), op, cevr))
        packages.append((name, arch, evr, location, provides, requires, conflicts))
    return packages


def main():
    if len(sys.argv) < 2:
        print("usage: repo-check.py REPO_DIR [--older N]", file=sys.stderr)
        sys.exit(2)
    repo_dir = sys.argv[1]
    packages = load_packages(repo_dir)
    if sys.argv[2:3] == ["--older"]:
        keep = int(sys.argv[3])
        groups = {}
        for pkg in packages:
            groups.setdefault((pkg[0], pkg[1]), []).append(pkg)
        for (name, _), group in sorted(groups.items()):
            versions = sorted({p[2] for p in group}, key=functools.cmp_to_key(evr_cmp), reverse=True)
            for p in group:
                if p[2] not in versions[:keep]:
                    print(name, p[3])
        return
    newest = {}
    for pkg in packages:
        name, arch, evr = pkg[0], pkg[1], pkg[2]
        if name.endswith("-debuginfo") or name.endswith("-debugsource"):
            continue
        if (name, arch) not in newest or evr_cmp(evr, newest[(name, arch)][2]) > 0:
            newest[(name, arch)] = pkg
    provided = {}
    for name, _, evr, _, provides, *_ in newest.values():
        provided.setdefault(name, []).append(evr)
        for pname, pevr in provides:
            provided.setdefault(pname, []).append(pevr)
    problems = []
    for name, _, evr, _, _, requires, conflicts in sorted(newest.values()):
        for dep, op, want in requires:
            if dep.startswith("("):
                continue
            if dep not in provided and "andromeda" not in dep:
                continue
            if not any((v is not None and satisfies(v, op, want)) or (v is None and not op) for v in provided.get(dep, [])):
                problems.append(f"{name} {evr[1]}-{evr[2]} needs {dep}")
        for dep, op, want in conflicts:
            for other in newest.values():
                if other[0] == dep and other[0] != name and satisfies(other[2], op, want):
                    problems.append(f"{name} {evr[1]}-{evr[2]} conflicts {other[0]} {other[2][1]}-{other[2][2]}")
    for p in problems:
        print(p)
    print(f"repo-check: {len(newest)} packages, {len(problems)} unmet", file=sys.stderr)
    sys.exit(1 if problems else 0)


if __name__ == "__main__":
    main()
