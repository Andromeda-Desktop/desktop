#!/usr/bin/env python3
"""Writes the licence notices of the Rust crates that a package links into one text file: a list of the crates with
their licences, then each licence text once, with the crates it covers. A package runs it after its cargo build
(pkg/PKGBUILD, tools/macos/terminal.sh), so the file always matches Cargo.lock.

Usage: rust-notices.py OUT Cargo.toml...

Dev and build dependencies are left out. All features count, so the list can hold a crate that only one distribution's
build links. A crate that ships no licence text gets the standard text of the licence it declares; one whose licence has
no standard text here is an error.
"""
import json
import os
import re
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
LICENCE_FILE = re.compile(r"(licen[sc]e|copying|copyright|notice|unlicense)", re.IGNORECASE)
TARGET = os.environ.get("CARGO_BUILD_TARGET", "x86_64-unknown-linux-gnu")
MIT = """Permission is hereby granted, free of charge, to any person obtaining a copy of this software and associated
documentation files (the "Software"), to deal in the Software without restriction, including without limitation the
rights to use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the Software, and to permit
persons to whom the Software is furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all copies or substantial portions of the
Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE
WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR
COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR
OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE."""


def linked(manifest):
    """The crates from outside the repository that the package of MANIFEST links, or its workspace if it has none."""
    run = subprocess.run(["cargo", "metadata", "--locked", "--format-version", "1", "--all-features",
                          "--filter-platform", TARGET, "--manifest-path", manifest], stdout=subprocess.PIPE, text=True)
    if run.returncode:
        sys.exit(f"rust-notices.py: cargo metadata failed for {manifest}")
    meta = json.loads(run.stdout)
    nodes = {node["id"]: node for node in meta["resolve"]["nodes"]}
    root = meta["resolve"]["root"]
    seen, queue = set(), [root] if root else list(meta["workspace_members"])
    while queue:
        crate = queue.pop()
        if crate not in seen:
            seen.add(crate)
            queue += [dep["pkg"] for dep in nodes[crate]["deps"]
                      if any(kind["kind"] is None for kind in dep["dep_kinds"])]
    return {(p["name"], p["version"]): p for p in meta["packages"] if p["id"] in seen and p["source"]}


def read(path):
    with open(path, encoding="utf-8", errors="replace") as f:
        return f.read().replace("\r", "").strip()


def texts(crate):
    """The licence texts in the crate's own files; of "MIT OR Apache-2.0" with a file each, the MIT one."""
    folder = os.path.dirname(crate["manifest_path"])
    files = []
    for top, dirs, names in os.walk(folder):
        here = os.path.relpath(top, folder)
        dirs[:] = [d for d in dirs if here == "." and re.fullmatch(r"licen[sc]es?", d, re.IGNORECASE)]
        files += [os.path.join(top, n) for n in sorted(names) if here != "." or LICENCE_FILE.match(n)]
    if crate["license_file"]:
        files.append(os.path.join(folder, crate["license_file"]))
    files = sorted({os.path.realpath(f) for f in files if not f.endswith((".rs", ".toml"))})
    declared = crate["license"] or ""
    if "MIT" in declared and " AND " not in declared:
        mit = [f for f in files if re.search(r"\bMIT\b", os.path.basename(f).replace("_", "-"))]
        if mit:
            files = mit + [f for f in files if "notice" in os.path.basename(f).lower()]
    return [text for text in map(read, files) if text]


def standard(crate):
    """The text of the declared licence, for a crate that ships none."""
    declared = crate["license"] or ""
    if "Apache-2.0" in declared:
        return read(os.path.join(ROOT, "licenses/Apache-2.0.txt"))
    if "MIT" in declared:
        authors = ", ".join(crate["authors"]) or f"the {crate['name']} authors"
        return f"MIT License\n\nCopyright (c) {authors}\n\n{MIT}"
    if declared.startswith("GPL-3.0"):
        return "GNU General Public License, version 3: the text is in LICENSE of the Andromeda source."
    sys.exit(f"rust-notices.py: {crate['name']} {crate['version']} ships no licence text and declares {declared!r}")


def main(out, manifests):
    crates = {}
    for manifest in manifests:
        crates.update(linked(manifest))
    groups = {}
    for key, crate in sorted(crates.items()):
        for text in texts(crate) or [standard(crate)]:
            groups.setdefault(" ".join(text.split()).lower(), (text, []))[1].append(" ".join(key))
    rule = "=" * 80
    with open(out, "w", encoding="utf-8") as f:
        f.write("The Rust crates linked into this package, with their licences.\n\n")
        for (name, version), crate in sorted(crates.items()):
            licence = crate["license"] or "see the text below"
            f.write(f"{name} {version}: {licence}. {crate['repository'] or 'https://crates.io/crates/' + name}\n")
        for text, names in groups.values():
            f.write(f"\n{rule}\n{', '.join(names)}\n{rule}\n\n{text}\n")
    print(f"rust-notices.py: {out}: {len(crates)} crates, {len(groups)} texts")


if __name__ == "__main__":
    if len(sys.argv) < 3:
        sys.exit("usage: rust-notices.py OUT Cargo.toml...")
    main(sys.argv[1], sys.argv[2:])
