#!/usr/bin/env python3
"""Checks that the newest version of every package in an Andromeda repository index installs with the newest of all
the others: each dependency on a package or virtual name that the index provides must be met by the newest versions.
Dependencies on names the index does not provide are left to the distro, except our own (andromeda*).
  tools/repo-check.py arch andromeda.db.tar.gz
  tools/repo-check.py apt Packages
Exit 1 lists every unmet dependency.
  tools/repo-check.py arch|apt INDEX --replaced
prints "<name> <file>" for each entry that another entry replaces outright (arch: replaces; apt: Replaces and
Conflicts), without a version: the index must not list it.
  tools/repo-check.py apt Packages --older N
prints "<name> <file>" for each entry older than the newest N versions of its package and architecture."""

import functools
import hashlib
import json
import re
import subprocess
import sys
import tarfile
from pathlib import Path


def vercmp(kind, a, b):
    if a == b:
        return 0
    if kind == "arch":
        return int(subprocess.run(["vercmp", a, b], capture_output=True, text=True, check=True).stdout)
    return deb_vercmp(a, b)


def deb_vercmp(a, b):
    """Debian policy 5.6.12: epoch, then upstream and revision compared by alternating non-digit and digit runs."""

    def split(v):
        epoch, _, rest = v.rpartition(":") if ":" in v else ("0", "", v)
        upstream, _, revision = rest.rpartition("-") if "-" in rest else (rest, "", "0")
        return int(epoch or 0), upstream, revision

    def order(c):
        return 0 if c == "~" else (ord(c) if c.isalpha() else ord(c) + 256) if c else 1

    def part(x, y):
        while x or y:
            xs = re.match(r"[^\d]*", x).group()
            ys = re.match(r"[^\d]*", y).group()
            for i in range(max(len(xs), len(ys))):
                cx = order(xs[i]) if i < len(xs) else (0 if i < len(ys) and ys[i] == "~" else 1)
                cy = order(ys[i]) if i < len(ys) else (0 if i < len(xs) and xs[i] == "~" else 1)
                if i >= len(xs):
                    cx = 1
                if i >= len(ys):
                    cy = 1
                if cx != cy:
                    return -1 if cx < cy else 1
            x, y = x[len(xs):], y[len(ys):]
            xd = re.match(r"\d*", x).group()
            yd = re.match(r"\d*", y).group()
            if int(xd or 0) != int(yd or 0):
                return -1 if int(xd or 0) < int(yd or 0) else 1
            x, y = x[len(xd):], y[len(yd):]
        return 0

    ea, ua, ra = split(a)
    eb, ub, rb = split(b)
    if ea != eb:
        return -1 if ea < eb else 1
    return part(ua, ub) or part(ra, rb)


def satisfies(kind, have, op, want):
    if not op:
        return True
    c = vercmp(kind, have, want)
    return {"=": c == 0, ">=": c >= 0, "<=": c <= 0, ">": c > 0, "<": c < 0, ">>": c > 0, "<<": c < 0}[op]


def arch_fields(path):
    with tarfile.open(path) as db:
        for member in db.getmembers():
            if not member.name.endswith("/desc"):
                continue
            fields, key = {}, None
            for line in db.extractfile(member).read().decode().splitlines():
                if line.startswith("%") and line.endswith("%"):
                    key = line.strip("%")
                    fields[key] = []
                elif line and key:
                    fields[key].append(line)
            yield {k: v[0] for k, v in fields.items() if v}, fields


def arch_packages(path):
    def split(s):
        return re.match(r"([^<>=]+)(?:(<=|>=|=|<|>)(.+))?$", s).groups()

    return [(f["NAME"], f["VERSION"], [split(d) for d in all_fields.get("DEPENDS", [])],
             [split(p) for p in all_fields.get("PROVIDES", [])],
             [split(c) for c in all_fields.get("CONFLICTS", []) + all_fields.get("BREAKS", [])],
             [split(r) for r in all_fields.get("REPLACES", [])], f["FILENAME"])
            for f, all_fields in arch_fields(path)]


def apt_stanzas(path):
    for stanza in Path(path).read_text().split("\n\n"):
        fields = dict(re.findall(r"^([A-Za-z0-9-]+): (.*)$", stanza, re.M))
        if "Package" in fields:
            yield fields, stanza


def apt_packages(path):
    def relations(text):
        out = []
        for alternative in filter(None, (part.strip() for part in text.split(","))):
            # An alternative group (a | b) counts as met when its first choice is met.
            m = re.match(r"([^\s(|]+)(?:\s*\((<<|<=|=|>=|>>)\s*([^)]+)\))?", alternative.split("|")[0].strip())
            out.append(m.groups())
        return out

    packages = []
    for fields, _ in apt_stanzas(path):
        packages.append((fields["Package"], fields["Version"], relations(fields.get("Depends", "") + "," +
                         fields.get("Pre-Depends", "")), relations(fields.get("Provides", "")),
                         relations(fields.get("Breaks", "") + "," + fields.get("Conflicts", "")),
                         [r for r in relations(fields.get("Replaces", "")) if r in relations(fields.get("Conflicts", ""))],
                         fields.get("Filename", "")))
    return packages


def apt_older(path, keep):
    entries = {}
    for fields, _ in apt_stanzas(path):
        entries.setdefault((fields["Package"], fields.get("Architecture", "")), []).append(fields)
    for (name, _), group in sorted(entries.items()):
        versions = sorted({f["Version"] for f in group}, key=functools.cmp_to_key(deb_vercmp), reverse=True)
        for f in group:
            if f["Version"] not in versions[:keep]:
                print(name, f.get("Filename", ""))


def apt_merge_builds(new, old):
    builds = {}
    for path in (new, old):
        for f, stanza in apt_stanzas(path):
            key = f["Package"], f.get("Architecture", "")
            versions = builds.setdefault(key, [])
            if any(deb_vercmp(f["Version"], version) == 0 for version in versions):
                if path == new:
                    sys.exit(f"repo-check: multiple builds of {key[0]} {f['Version']} ({key[1]})")
                continue
            versions.append(f["Version"])
            print(stanza.strip("\n"), end="\n\n")


def asset(kind, name, size, sha256):
    suffix = ".pkg.tar.zst" if kind == "arch" else ".deb"
    if (not re.fullmatch(r"[A-Za-z0-9+@_~.-]+" + re.escape(suffix), name)
            or type(size) is not int or size <= 0 or not re.fullmatch(r"[a-f0-9]{64}", sha256)):
        raise ValueError(f"invalid package metadata for {name}")
    return dict(file=name, size=size, sha256=sha256)


def asset_list(assets):
    ordered = sorted(assets, key=lambda f: f["file"])
    if not ordered or len({f["file"] for f in ordered}) != len(ordered):
        raise ValueError("empty package list or duplicate asset names")
    return ordered


def local_assets(kind, directory):
    pattern = "*.pkg.tar.zst" if kind == "arch" else "*.deb"
    result = []
    for path in Path(directory).glob(pattern):
        if not path.is_file() or path.is_symlink():
            raise ValueError(f"not a regular package: {path}")
        with path.open("rb") as stream:
            result.append(asset(kind, path.name.replace(":", "."), path.stat().st_size,
                                hashlib.file_digest(stream, "sha256").hexdigest()))
    return asset_list(result)


def index_assets(kind, path, latest):
    if kind == "arch":
        keys = "NAME", "VERSION", "ARCH", "FILENAME", "CSIZE", "SHA256SUM"
        rows = arch_fields(path)
    else:
        keys = "Package", "Version", "Architecture", "Filename", "Size", "SHA256"
        rows = apt_stanzas(path)
    groups = {}
    for fields, _ in rows:
        name, version, arch, file, size, digest = (fields[k] for k in keys)
        entries = groups.setdefault((name, arch), {})
        data = asset(kind, file.removeprefix("./"), int(size), digest.lower())
        if any(vercmp(kind, version, previous) == 0 for previous in entries):
            raise ValueError(f"multiple builds of {name} {version} ({arch})")
        entries[version] = data
    if latest:
        compare = functools.cmp_to_key(lambda a, b: vercmp(kind, a, b))
        return asset_list(entries[max(entries, key=compare)] for entries in groups.values())
    return asset_list(data for entries in groups.values() for data in entries.values())


def check_assets(kind, actual, manifest, subset=False):
    expected = json.loads(Path(manifest).read_text())
    if expected != asset_list(asset(kind, f["file"], f["size"], f["sha256"]) for f in expected):
        raise ValueError("invalid tested package list")
    if subset:
        by_name = {f["file"]: f for f in actual}
        actual = [by_name.get(f["file"]) for f in expected]
    if actual != expected:
        raise ValueError("package names, sizes or SHA-256 differ from the tested set")


def main():
    kind, path = sys.argv[1], sys.argv[2]
    mode = sys.argv[3:4]
    if mode == ["--local-assets"]:
        print(json.dumps(local_assets(kind, path)))
        return
    if mode == ["--verify-files"]:
        check_assets(kind, local_assets(kind, path), sys.argv[4])
        return
    if mode in (["--verify-latest"], ["--verify-exact"], ["--contains-assets"]):
        check_assets(kind, index_assets(kind, path, mode == ["--verify-latest"]), sys.argv[4],
                     subset=mode == ["--contains-assets"])
        return
    if mode == ["--merge-builds"]:
        apt_merge_builds(path, sys.argv[4])
        return
    if kind == "apt" and sys.argv[3:4] == ["--older"]:
        apt_older(path, int(sys.argv[4]))
        return
    packages = arch_packages(path) if kind == "arch" else apt_packages(path)
    if sys.argv[3:] == ["--release-versions"]:
        for name, version, *_ in packages:
            if name in ("andromeda", "andromeda-libdesk", "andromeda-libdesk-git"):
                version = version.split(":")[-1].split("-")[0]
                if re.fullmatch(r"\d+\.\d+\.\d+", version):
                    print(name.removesuffix("-git"), version)
        return
    if sys.argv[3:4] == ["--no-downgrade"]:
        previous = (arch_packages if kind == "arch" else apt_packages)(sys.argv[4])
        newest = {}
        for name, version, *_ in packages:
            if name not in newest or vercmp(kind, version, newest[name]) > 0:
                newest[name] = version
        downgraded = set()
        for name, version, *_ in previous:
            if name in newest and vercmp(kind, newest[name], version) < 0:
                downgraded.add(f"{name}: {version} -> {newest[name]}")
        if downgraded:
            sys.exit("::error::index would downgrade " + ", ".join(sorted(downgraded)))
        return
    if sys.argv[3:] == ["--replaced"]:
        gone = {r for p in packages for r, op, _ in p[5] if not op and r != p[0]}
        for p in packages:
            if p[0] in gone:
                print(p[0], p[6])
        return
    newest = {}
    for package in packages:
        # A debug symbol package pins its exact package; a missing newer one only means no symbols.
        if sys.argv[3:] != ["--include-debug"] and package[0].endswith("-dbgsym"):
            continue
        if package[0] not in newest or vercmp(kind, package[1], newest[package[0]][1]) > 0:
            newest[package[0]] = package
    # name -> versions that provide it among the newest packages (None: provided without a version).
    provided = {}
    for name, version, _, provides, *_ in newest.values():
        provided.setdefault(name, []).append(version)
        for p, _, v in provides:
            provided.setdefault(p, []).append(v)
    problems = []
    for name, version, depends, _, conflicts, *_ in sorted(newest.values()):
        for dep, op, want in depends:
            # A name the index does not provide is the distro's, unless it is one of ours (andromeda*).
            if dep not in provided and "andromeda" not in dep:
                continue
            if not any(v is not None and satisfies(kind, v, op, want) or (v is None and not op)
                       for v in provided.get(dep, [])):
                problems.append(f"{name} {version} needs {dep}{' ' + op + ' ' + want if op else ''}; "
                                f"the index offers {', '.join(v or '(unversioned)' for v in provided.get(dep, [])) or 'nothing'}")
        for dep, op, want in conflicts:
            for other in newest.values():
                if other[0] == dep and other[0] != name and satisfies(kind, other[1], op, want):
                    problems.append(f"{name} {version} breaks {other[0]} {other[1]}")
    for problem in problems:
        print(problem)
    print(f"repo-check: {len(newest)} packages, {len(problems)} unmet", file=sys.stderr)
    sys.exit(1 if problems else 0)


if __name__ == "__main__":
    try:
        main()
    except (KeyError, OSError, TypeError, ValueError, tarfile.TarError) as exc:
        sys.exit(f"repo-check: {exc}")
