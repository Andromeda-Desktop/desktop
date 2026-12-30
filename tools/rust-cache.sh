#!/usr/bin/env bash
# Caches external crates.io build artifacts from cargo's release target dirs while dropping workspace crates.
#   tools/rust-cache.sh key <distro> <root>              reads rustc + build flags on stdin; prints key=
#   tools/rust-cache.sh check <target-dir>               discards an incomplete or symlinked restored cache dir
#   tools/rust-cache.sh trim [--max-mb N] <dir> <Cargo.lock>...
set -euo pipefail

usage() {
  echo "usage: $0 key <distro> <root> | check <target-dir> | trim [--max-mb N] <target-dir> <Cargo.lock>..." >&2
  exit 2
}

cmd_key() {
  (($# == 2)) || usage
  local distro=$1 root=$2
  [[ $distro =~ ^[a-z0-9][a-z0-9.-]*$ ]] || { echo "rust-cache: invalid distro: $distro" >&2; exit 2; }
  local flags
  flags=$(cat)
  [[ -n $flags ]] || { echo "rust-cache: empty build flags input" >&2; exit 1; }
  local env_hash lock_hash
  env_hash=$(printf 'schema=v1\ndistro=%s\n%s\n' "$distro" "$flags" | sha256sum | cut -c 1-16)
  lock_hash=$(python3 - "$root" <<'PY'
import glob, hashlib, os, re, sys

root = sys.argv[1]
h = hashlib.sha256()

def add_bytes(label, data):
    h.update(f"{label}\0{len(data)}\0".encode())
    h.update(data)

locks = [
    "system/Cargo.lock",
    "andromeda-preview/helper/Cargo.lock",
    "andromeda-preview/pdf/Cargo.lock",
    "andromeda-preview/thumbnailer/Cargo.lock",
    "indexer/extract/Cargo.lock",
]
for rel in locks:
    path = os.path.join(root, rel)
    if not os.path.isfile(path):
        sys.exit(f"rust-cache: missing {rel}")
    with open(path, "rb") as f:
        add_bytes(rel, f.read())

# greetd is fetched during prepare(), so pin its PKGBUILD source line and local patches instead of greetd/Cargo.lock.
pkgbuild = os.path.join(root, "pkg/PKGBUILD")
with open(pkgbuild, encoding="utf-8") as f:
    greetd_lines = [line.strip() for line in f if re.search(r'^\s*"greetd::', line)]
if not greetd_lines:
    sys.exit("rust-cache: missing greetd source pin in pkg/PKGBUILD")
add_bytes("pkg/PKGBUILD:greetd", "\n".join(greetd_lines).encode())

patches = sorted(glob.glob(os.path.join(root, "session/greetd/patches/*.patch")))
if not patches:
    sys.exit("rust-cache: no greetd patches found")
for path in patches:
    rel = os.path.relpath(path, root)
    with open(path, "rb") as f:
        add_bytes(rel, f.read())

print(h.hexdigest()[:16])
PY
)
  # Exact only: with a fallback to other lock files, old versions of a crate would pile up in the cache.
  echo "key=rust-pkg-$distro-$env_hash-$lock_hash"
}

cmd_check() {
  (($# == 1)) || usage
  local dir=$1
  if [[ -L $dir ]]; then
    echo "rust-cache: discarding symlinked $dir" >&2
    rm -f "$dir"
    return 0
  fi
  [[ -e $dir ]] || return 0
  if [[ ! -d $dir ]]; then
    echo "rust-cache: discarding non-directory $dir" >&2
    rm -f "$dir"
    return 0
  fi
  # An empty dir stands for a cold cache mount point.
  if [[ -z $(ls -A "$dir") ]]; then
    return 0
  fi
  local sub
  for sub in release release/.fingerprint release/build release/deps; do
    if [[ -L $dir/$sub || ! -d $dir/$sub ]]; then
      echo "rust-cache: discarding incomplete $dir (missing $sub)" >&2
      rm -rf "$dir"
      return 0
    fi
  done
}

cmd_trim() {
  local max_mb=
  if [[ ${1:-} == --max-mb ]]; then
    (($# >= 2)) || usage
    max_mb=$2
    [[ $max_mb =~ ^[0-9]+$ ]] || { echo "rust-cache: invalid --max-mb: $max_mb" >&2; exit 2; }
    shift 2
  fi
  (($# >= 2)) || usage
  python3 - "$max_mb" "$@" <<'PY'
import os, re, shutil, sys, tomllib

max_mb = int(sys.argv[1]) if sys.argv[1] else None
target = sys.argv[2]
locks = sys.argv[3:]

for lock in locks:
    if not os.path.isfile(lock):
        sys.exit(f"rust-cache: missing lockfile: {lock}")

local_names = set()
ext_names = set()
for lock in locks:
    with open(lock, "rb") as f:
        data = tomllib.load(f)
    for pkg in data.get("package", []):
        name = pkg["name"]
        if pkg.get("source"):
            ext_names.add(name)
        else:
            local_names.add(name)
ext_names -= local_names

release = os.path.join(target, "release")
if os.path.islink(target) or not os.path.isdir(release) or os.path.islink(release):
    if os.path.islink(target):
        os.unlink(target)
    elif os.path.isdir(target):
        shutil.rmtree(target)
    print(f"rust-cache: {target}: nothing to keep")
    sys.exit(0)

def remove(path):
    if os.path.islink(path) or not os.path.isdir(path):
        os.unlink(path)
    else:
        shutil.rmtree(path)

removed = 0
for entry in os.scandir(target):
    if entry.name != "release":
        remove(entry.path)
        removed += 1

keep_top = {".fingerprint", "build", "deps"}
for entry in os.scandir(release):
    if entry.name not in keep_top:
        remove(entry.path)
        removed += 1

fp_re = re.compile(r"^(.+)-([0-9a-f]{16})$")
dep_re = re.compile(r"^(.+)-([0-9a-f]{16})(?:\..+)?$")

keep_hashes = set()
drop_hashes = set()
fp_dir = os.path.join(release, ".fingerprint")
if os.path.isdir(fp_dir) and not os.path.islink(fp_dir):
    for entry in os.scandir(fp_dir):
        m = fp_re.match(entry.name)
        if not m:
            remove(entry.path)
            removed += 1
            continue
        pkg, digest = m.groups()
        if entry.is_dir(follow_symlinks=False) and pkg in ext_names:
            keep_hashes.add(digest)
        else:
            drop_hashes.add(digest)
            remove(entry.path)
            removed += 1
elif os.path.lexists(fp_dir):
    remove(fp_dir)
    removed += 1

keep_hashes -= drop_hashes

build_dir = os.path.join(release, "build")
if os.path.isdir(build_dir) and not os.path.islink(build_dir):
    for entry in os.scandir(build_dir):
        m = fp_re.match(entry.name)
        if m and entry.is_dir(follow_symlinks=False) and m.group(1) in ext_names and m.group(2) in keep_hashes:
            continue
        remove(entry.path)
        removed += 1
elif os.path.lexists(build_dir):
    remove(build_dir)
    removed += 1

deps_dir = os.path.join(release, "deps")
if os.path.isdir(deps_dir) and not os.path.islink(deps_dir):
    for entry in os.scandir(deps_dir):
        m = dep_re.match(entry.name)
        if m and entry.is_file(follow_symlinks=False) and m.group(2) in keep_hashes:
            continue
        remove(entry.path)
        removed += 1
elif os.path.lexists(deps_dir):
    remove(deps_dir)
    removed += 1

total_bytes = 0
kept_files = 0
for dirpath, _, filenames in os.walk(release, followlinks=False):
    for fname in filenames:
        fpath = os.path.join(dirpath, fname)
        st = os.lstat(fpath)
        total_bytes += st.st_size
        kept_files += 1

kept_mb = total_bytes / (1000 * 1000)
print(f"rust-cache: {target}: {kept_mb:.1f} MB kept ({kept_files} files, {removed} entries removed)")
if max_mb is not None and kept_mb > max_mb:
    print(f"::warning::rust-cache: {target} is {kept_mb:.1f} MB (limit {max_mb} MB); skipping save", file=sys.stderr)
    sys.exit(1)
PY
}

case ${1:-} in
  key) shift; cmd_key "$@" ;;
  check) shift; cmd_check "$@" ;;
  trim) shift; cmd_trim "$@" ;;
  *) usage ;;
esac
