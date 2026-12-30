#!/usr/bin/env python3
"""Checks RPM repository metadata (repodata/repomd.xml -> primary XML) for unmet andromeda* dependencies,
downgrades, metadata integrity, and old version pruning.
  packaging/rpm/repo-check.py REPO_DIR
  packaging/rpm/repo-check.py REPO_DIR --older N
  packaging/rpm/repo-check.py REPO_DIR --prune N
  packaging/rpm/repo-check.py REPO_DIR --verify-repomd
  packaging/rpm/repo-check.py REPO_DIR --metadata-files
  packaging/rpm/repo-check.py REPO_DIR --package-files
  packaging/rpm/repo-check.py NEW_REPO_DIR --check-downgrade BASE_REPO_DIR
Requires rpm Python bindings (python3-rpm) or rpmdev-vercmp for exact RPM EVR comparisons."""

import functools
import gzip
import hashlib
import io
import lzma
import os
import subprocess
import sys
import time
import xml.etree.ElementTree as ET

COMMON_NS = "http://linux.duke.edu/metadata/common"
RPM_NS = "http://linux.duke.edu/metadata/rpm"
REPO_NS = "http://linux.duke.edu/metadata/repo"
FILELISTS_NS = "http://linux.duke.edu/metadata/filelists"
OTHER_NS = "http://linux.duke.edu/metadata/other"
TYPE_NS = {
    "primary": ("", COMMON_NS, {"rpm": RPM_NS}),
    "filelists": ("", FILELISTS_NS, {}),
    "other": ("", OTHER_NS, {}),
}
SQLITE_TYPES = {"primary_db", "filelists_db", "other_db"}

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
        return io.BytesIO(data)
    return open(path, "rb")


def parse_repomd(repo_dir):
    repomd_path = os.path.join(repo_dir, "repodata", "repomd.xml")
    return ET.parse(repomd_path).getroot()


def safe_rel_href(href, prefix):
    if not href or not href.startswith(prefix):
        raise RuntimeError(f"unexpected metadata href '{href}' (expected prefix '{prefix}')")
    rest = href[len(prefix):]
    if not rest or "/" in rest or rest in (".", ".."):
        raise RuntimeError(f"unsafe href '{href}'")
    return rest


def repomd_entries(repo_dir):
    root = parse_repomd(repo_dir)
    entries = {}
    for data in root.findall(f"{{{REPO_NS}}}data"):
        dtype = data.get("type")
        loc = data.find(f"{{{REPO_NS}}}location")
        if dtype and loc is not None:
            entries[dtype] = (data, loc.get("href", ""))
    return root, entries


def primary_href(repo_dir):
    _, entries = repomd_entries(repo_dir)
    if "primary" not in entries:
        raise RuntimeError("repomd.xml has no primary metadata entry")
    return entries["primary"][1]


def pkgid_of_primary(pkg):
    el = pkg.find(f"{{{COMMON_NS}}}checksum[@pkgid='YES']")
    if el is None:
        el = pkg.find(f"{{{COMMON_NS}}}checksum")
    return (el.text or "").strip() if el is not None else ""


def pkg_evr(pkg):
    ver_el = pkg.find(f"{{{COMMON_NS}}}version")
    return (ver_el.get("epoch", "0"), ver_el.get("ver", "0"), ver_el.get("rel", "0"))


def load_packages(repo_dir):
    href = primary_href(repo_dir)
    safe_rel_href(href, "repodata/")
    with open_metadata(os.path.join(repo_dir, href)) as fh:
        root = ET.parse(fh).getroot()
    packages = []
    for pkg in root.findall(f"{{{COMMON_NS}}}package"):
        name = pkg.findtext(f"{{{COMMON_NS}}}name")
        arch = pkg.findtext(f"{{{COMMON_NS}}}arch")
        evr = pkg_evr(pkg)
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


def digest_file(path, algo):
    try:
        h = hashlib.new(algo)
    except ValueError as exc:
        raise RuntimeError(f"unsupported checksum type '{algo}'") from exc
    with open(path, "rb") as fh:
        for chunk in iter(lambda: fh.read(1 << 16), b""):
            h.update(chunk)
    return h.hexdigest()


def verify_repomd(repo_dir):
    root = parse_repomd(repo_dir)
    entries = root.findall(f"{{{REPO_NS}}}data")
    if not any(d.get("type") == "primary" for d in entries):
        raise RuntimeError("repomd.xml has no primary metadata entry")
    for data in entries:
        dtype = data.get("type", "?")
        loc = data.find(f"{{{REPO_NS}}}location")
        if loc is None:
            raise RuntimeError(f"repomd.xml entry '{dtype}' has no location")
        name = safe_rel_href(loc.get("href", ""), "repodata/")
        path = os.path.join(repo_dir, "repodata", name)
        if not os.path.isfile(path):
            raise RuntimeError(f"missing metadata file repodata/{name}")
        size_text = data.findtext(f"{{{REPO_NS}}}size")
        if size_text is not None:
            actual_size = os.path.getsize(path)
            if actual_size != int(size_text):
                raise RuntimeError(f"size mismatch for repodata/{name}: got {actual_size}, expected {size_text}")
        ck = data.find(f"{{{REPO_NS}}}checksum")
        if ck is None or not ck.get("type") or not ck.text:
            raise RuntimeError(f"repomd.xml entry '{dtype}' has no checksum")
        actual = digest_file(path, ck.get("type"))
        if actual != ck.text.strip():
            raise RuntimeError(f"checksum mismatch for repodata/{name}: got {actual}, expected {ck.text.strip()}")


def check_downgrade(new_dir, base_dir):
    if not os.path.isfile(os.path.join(base_dir, "repodata", "repomd.xml")):
        return []
    base_max = {}
    for name, arch, evr, *_ in load_packages(base_dir):
        key = (name, arch)
        if key not in base_max or evr_cmp(evr, base_max[key]) > 0:
            base_max[key] = evr
    problems = []
    for name, arch, evr, *_ in load_packages(new_dir):
        key = (name, arch)
        if key in base_max and evr_cmp(evr, base_max[key]) < 0:
            cur = f"{evr[0]}:{evr[1]}-{evr[2]}"
            old = f"{base_max[key][0]}:{base_max[key][1]}-{base_max[key][2]}"
            problems.append(f"{name}.{arch} {cur} is older than published {old}")
    return problems


def serialize_xml(root, default_ns, extra_ns):
    ET.register_namespace("", default_ns)
    for prefix, uri in extra_ns.items():
        ET.register_namespace(prefix, uri)
    return ET.tostring(root, encoding="utf-8", xml_declaration=True) + b"\n"


def write_gz_metadata(repodata_dir, dtype, raw_bytes, ts):
    open_sum = hashlib.sha256(raw_bytes).hexdigest()
    buf = io.BytesIO()
    with gzip.GzipFile(filename="", mode="wb", fileobj=buf, mtime=0) as gz:
        gz.write(raw_bytes)
    comp_bytes = buf.getvalue()
    comp_sum = hashlib.sha256(comp_bytes).hexdigest()
    name = f"{comp_sum}-{dtype}.xml.gz"
    tmp = os.path.join(repodata_dir, name + ".tmp")
    final = os.path.join(repodata_dir, name)
    with open(tmp, "wb") as fh:
        fh.write(comp_bytes)
    os.replace(tmp, final)
    el = ET.Element(f"{{{REPO_NS}}}data", {"type": dtype})
    ET.SubElement(el, f"{{{REPO_NS}}}checksum", {"type": "sha256"}).text = comp_sum
    ET.SubElement(el, f"{{{REPO_NS}}}open-checksum", {"type": "sha256"}).text = open_sum
    ET.SubElement(el, f"{{{REPO_NS}}}location", {"href": f"repodata/{name}"})
    ET.SubElement(el, f"{{{REPO_NS}}}timestamp").text = str(ts)
    ET.SubElement(el, f"{{{REPO_NS}}}size").text = str(len(comp_bytes))
    ET.SubElement(el, f"{{{REPO_NS}}}open-size").text = str(len(raw_bytes))
    return el, name


def prune_repo(repo_dir, keep):
    repodata_dir = os.path.join(repo_dir, "repodata")
    repomd_root, entries = repomd_entries(repo_dir)
    if "primary" not in entries:
        raise RuntimeError("repomd.xml has no primary metadata entry")
    parsed = {}
    for dtype in ("primary", "filelists", "other"):
        if dtype not in entries:
            continue
        name = safe_rel_href(entries[dtype][1], "repodata/")
        with open_metadata(os.path.join(repodata_dir, name)) as fh:
            parsed[dtype] = (name, ET.parse(fh).getroot())

    p_root = parsed["primary"][1]
    p_pkgs = p_root.findall(f"{{{COMMON_NS}}}package")
    groups = {}
    for pkg in p_pkgs:
        groups.setdefault((pkg.findtext(f"{{{COMMON_NS}}}name"), pkg.findtext(f"{{{COMMON_NS}}}arch")), set()).add(pkg_evr(pkg))
    keep_evrs = {
        key: set(sorted(evrs, key=functools.cmp_to_key(evr_cmp), reverse=True)[:keep])
        for key, evrs in groups.items()
    }
    seen_evr = set()
    keep_pkgids = set()
    kept_primary = []
    changed = False
    for pkg in p_pkgs:
        key = (pkg.findtext(f"{{{COMMON_NS}}}name"), pkg.findtext(f"{{{COMMON_NS}}}arch"))
        evr = pkg_evr(pkg)
        evr_key = (key[0], key[1], evr)
        pid = pkgid_of_primary(pkg)
        if evr in keep_evrs[key] and evr_key not in seen_evr and (not pid or pid not in keep_pkgids):
            seen_evr.add(evr_key)
            if pid:
                keep_pkgids.add(pid)
            kept_primary.append(pkg)
        else:
            changed = True

    filtered = {"primary": kept_primary}
    for dtype, ns in (("filelists", FILELISTS_NS), ("other", OTHER_NS)):
        if dtype not in parsed:
            continue
        pkgs = parsed[dtype][1].findall(f"{{{ns}}}package")
        seen_pid = set()
        kept = []
        for pkg in pkgs:
            pid = (pkg.get("pkgid") or "").strip()
            if pid in keep_pkgids and pid not in seen_pid:
                seen_pid.add(pid)
                kept.append(pkg)
            else:
                changed = True
        filtered[dtype] = kept

    if not changed and not any(t in entries for t in SQLITE_TYPES):
        return

    ts = int(time.time())
    new_repomd = ET.Element(f"{{{REPO_NS}}}repomd")
    rev = repomd_root.find(f"{{{REPO_NS}}}revision")
    new_rev = ET.SubElement(new_repomd, f"{{{REPO_NS}}}revision")
    new_rev.text = str(ts) if rev is None else (rev.text or str(ts))
    new_names = set()
    old_names = set()
    for dtype, (_, root) in parsed.items():
        old_names.add(parsed[dtype][0])
        ns_prefix, default_ns, extra_ns = TYPE_NS[dtype]
        for child in list(root):
            root.remove(child)
        for pkg in filtered[dtype]:
            root.append(pkg)
        root.set("packages", str(len(filtered[dtype])))
        raw = serialize_xml(root, default_ns, extra_ns)
        data_el, new_name = write_gz_metadata(repodata_dir, dtype, raw, ts)
        new_repomd.append(data_el)
        new_names.add(new_name)

    for data in repomd_root.findall(f"{{{REPO_NS}}}data"):
        dtype = data.get("type")
        if dtype in parsed:
            continue
        if dtype in SQLITE_TYPES:
            loc = data.find(f"{{{REPO_NS}}}location")
            if loc is not None:
                old_names.add(safe_rel_href(loc.get("href", ""), "repodata/"))
            continue
        new_repomd.append(data)

    repomd_bytes = serialize_xml(new_repomd, REPO_NS, {"rpm": RPM_NS})
    repomd_tmp = os.path.join(repodata_dir, "repomd.xml.tmp")
    with open(repomd_tmp, "wb") as fh:
        fh.write(repomd_bytes)
    os.replace(repomd_tmp, os.path.join(repodata_dir, "repomd.xml"))
    for name in old_names - new_names:
        old_path = os.path.join(repodata_dir, name)
        if os.path.exists(old_path):
            os.remove(old_path)


def main():
    if len(sys.argv) < 2:
        print("usage: repo-check.py REPO_DIR [--older N | --prune N | --verify-repomd | --metadata-files | --package-files | --check-downgrade BASE_DIR]", file=sys.stderr)
        sys.exit(2)
    repo_dir = sys.argv[1]
    cmd = sys.argv[2:]
    if cmd == ["--verify-repomd"]:
        try:
            verify_repomd(repo_dir)
        except Exception as exc:
            print(f"repo-check: {exc}", file=sys.stderr)
            sys.exit(1)
        return
    if cmd == ["--metadata-files"]:
        root = parse_repomd(repo_dir)
        for data in root.findall(f"{{{REPO_NS}}}data"):
            loc = data.find(f"{{{REPO_NS}}}location")
            if loc is not None:
                print(safe_rel_href(loc.get("href", ""), "repodata/"))
        return
    if cmd == ["--package-files"]:
        for _, _, _, location, *_ in load_packages(repo_dir):
            safe_rel_href(location, "packages/")
            print(location)
        return
    if cmd[:1] == ["--check-downgrade"] and len(cmd) == 2:
        problems = check_downgrade(repo_dir, cmd[1])
        for p in problems:
            print(p, file=sys.stderr)
        sys.exit(1 if problems else 0)
    if cmd[:1] == ["--prune"] and len(cmd) == 2:
        prune_repo(repo_dir, int(cmd[1]))
        return
    packages = load_packages(repo_dir)
    if cmd[:1] == ["--older"] and len(cmd) == 2:
        keep = int(cmd[1])
        groups = {}
        for pkg in packages:
            groups.setdefault((pkg[0], pkg[1]), []).append(pkg)
        for (name, _), group in sorted(groups.items()):
            versions = sorted({p[2] for p in group}, key=functools.cmp_to_key(evr_cmp), reverse=True)
            for p in group:
                if p[2] not in versions[:keep]:
                    print(name, p[3])
        return
    if cmd:
        print(f"repo-check: unknown arguments: {' '.join(cmd)}", file=sys.stderr)
        sys.exit(2)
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
