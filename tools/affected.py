#!/usr/bin/env python3
"""Print the modules a change between BASE and HEAD (or paths on stdin) can affect."""
import collections
import importlib.util
import json
import os
import re
import subprocess
import sys
import tomllib

TOOLS = os.path.dirname(os.path.abspath(__file__))
ALL_DIRS = frozenset({"protocol", "tools", ".github", "pkg", "debian"})
# Read at test or package time by compositor/tests/meson.build, pkg/PKGBUILD and tools/macos/notices.py.
RUNTIME_MD = frozenset({"CREDITS.md", "compositor/docs/user/actions.md"})
PACKAGE_LIST_NAMES = frozenset({
    "dockerfile",
    "containerfile",
    "pkgbuild",
    "packages.txt",
    "packages.list",
    "packages.toml",
    "images.txt",
    "images.list",
    "images.toml",
    "image-list.txt",
    "image-list.toml",
    "package-list.txt",
    "package-list.toml",
})
PACKAGE_LIST_PREFIXES = ("dockerfile.", "containerfile.", "pkglist")
PACKAGE_LIST_SUFFIXES = (".dockerfile", ".containerfile", ".packages", ".pkglist", ".spec")
E2E_SCRIPT_RE = re.compile(r"^tests/e2e/[^/]+\.sh$")
SOURCE_LINE_RE = re.compile(r"""^(?:source|\.)\s+(.+)$""")
DIRNAME_SELF_RE = re.compile(r"""^\$\(dirname\s+["']?(?:\$0|\$\{0\}|\$BASH_SOURCE|\$\{BASH_SOURCE\[0\]\})["']?\)/(.+)$""")


def load_module_check():
    path = os.path.join(TOOLS, "module-check.py")
    spec = importlib.util.spec_from_file_location("module_check", path)
    if spec is None or spec.loader is None:
        raise RuntimeError(f"cannot load {path}")
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def discover_apps(root):
    apps_dir = os.path.join(root, "apps")
    if not os.path.isdir(apps_dir):
        return []
    return sorted(
        f"apps/{entry.name}"
        for entry in os.scandir(apps_dir)
        if entry.is_dir() and not entry.name.startswith(".")
    )


def all_modules(modules, apps):
    return sorted(
        {
            *apps,
            *(name for name, info in modules.items() if name != "apps" and not info.get("meta")),
            "bench",
            "docs",
            "tests/e2e",
        }
    )


def normalize_rel(raw):
    path = raw.strip().replace("\\", "/")
    while path.startswith("./"):
        path = path[2:]
    if not path or path.startswith("/"):
        return None
    parts = [p for p in path.split("/") if p]
    if not parts or any(p == ".." for p in parts):
        return None
    return "/".join(parts)


def resolve_sourced_target(script_rel, rhs, root):
    token = rhs.split("#", 1)[0].split(";", 1)[0].split("||", 1)[0].split("&&", 1)[0].strip()
    if len(token) >= 2 and token[0] == token[-1] and token[0] in ('"', "'"):
        token = token[1:-1]
    elif token.startswith('"') and token.endswith('"'):
        token = token[1:-1]
    token = token.replace('"', "").replace("'", "")
    if not token:
        return None
    m = DIRNAME_SELF_RE.match(token)
    if m:
        candidate = os.path.join(os.path.dirname(script_rel), m.group(1))
    elif token.startswith("$E2E_DIR/") or token.startswith("${E2E_DIR}/"):
        candidate = os.path.join("tests/e2e", token.split("/", 1)[1])
    elif token.startswith("$ROOT/") or token.startswith("${ROOT}/"):
        candidate = token.split("/", 1)[1]
    elif "$" in token:
        return None
    else:
        candidate = token
    rel = os.path.relpath(os.path.normpath(os.path.join(root, candidate)), root).replace(os.sep, "/")
    if rel.startswith("../") or rel == "..":
        return None
    return rel if os.path.isfile(os.path.join(root, rel)) else None


def find_e2e_helpers(root):
    e2e_dir = os.path.join(root, "tests/e2e")
    if not os.path.isdir(e2e_dir):
        return set()
    queue = collections.deque(
        f"tests/e2e/{entry.name}"
        for entry in os.scandir(e2e_dir)
        if entry.is_file() and entry.name.endswith(".sh")
    )
    helpers = set()
    seen = set()
    while queue:
        rel = queue.popleft()
        if rel in seen:
            continue
        seen.add(rel)
        full = os.path.join(root, rel)
        with open(full, encoding="utf-8", errors="ignore") as fh:
            for line in fh:
                stripped = line.strip()
                if not stripped or stripped.startswith("#"):
                    continue
                m = SOURCE_LINE_RE.match(stripped)
                if not m:
                    continue
                target = resolve_sourced_target(rel, m.group(1), root)
                if target and target not in seen:
                    helpers.add(target)
                    queue.append(target)
    return helpers


def is_image_or_package_list(base):
    low = base.lower()
    return (
        low in PACKAGE_LIST_NAMES
        or low.startswith(PACKAGE_LIST_PREFIXES)
        or low.endswith(PACKAGE_LIST_SUFFIXES)
    )


def is_justfile(base):
    low = base.lower()
    return low == "justfile" or low.endswith(".just")


def cargo_is_workspace(root, path):
    base = os.path.basename(path)
    if base not in ("Cargo.toml", "Cargo.lock"):
        return False
    manifest = path if base == "Cargo.toml" else os.path.join(os.path.dirname(path), "Cargo.toml")
    full = os.path.join(root, manifest)
    if not os.path.isfile(full):
        return True
    try:
        with open(full, "rb") as fh:
            data = tomllib.load(fh)
    except Exception:
        return True
    return "workspace" in data


def refine_module(path, root, mc, is_full_path):
    target = path if is_full_path else os.path.join(root, path)
    mod = mc.module_of(target)
    if mod != "apps":
        return mod
    rel = os.path.relpath(os.path.normpath(target), root)
    parts = rel.split(os.sep)
    if len(parts) >= 2 and os.path.isdir(os.path.join(root, "apps", parts[1])):
        return f"apps/{parts[1]}"
    return None


def build_reverse_deps(root, mc, modules, apps, real_edges):
    deps = {m: set() for m in all_modules(modules, apps)}
    for name, info in modules.items():
        if info.get("meta"):
            continue
        targets = apps if name == "apps" else [name]
        for target in targets:
            for dep in info.get("deps", []):
                if dep == "apps":
                    deps.setdefault(target, set()).update(apps)
                else:
                    deps.setdefault(target, set()).add(dep)
    for src_path, dst_target in real_edges:
        src = refine_module(src_path, root, mc, is_full_path=False)
        dst = refine_module(dst_target, root, mc, is_full_path=True)
        # subprojects/ holds only links for the one build of the packages.
        if src and dst and dst != src and src != "subprojects":
            deps.setdefault(src, set()).add(dst)
    rdeps = collections.defaultdict(set)
    for mod, mod_deps in deps.items():
        for dep in mod_deps:
            rdeps[dep].add(mod)
    return rdeps


def classify_paths(paths, root, modules, apps, e2e_helpers):
    direct = set()
    for raw in sorted(set(paths)):
        path = normalize_rel(raw)
        if path is None:
            return None, f"unrecognized path {raw!r}"
        if path.lower().endswith(".md") and path not in RUNTIME_MD:
            continue
        if path == "docs/modules.toml":
            return None, "docs/modules.toml changed"
        parts = path.split("/")
        top = parts[0]
        base = parts[-1]
        if top in ALL_DIRS:
            return None, f"{path} is in {top}/"
        if is_justfile(base):
            return None, f"{path} is a justfile"
        if cargo_is_workspace(root, path):
            return None, f"{path} belongs to a Cargo workspace"
        if is_image_or_package_list(base):
            return None, f"{path} is an image or package list"
        if top == "tests":
            if E2E_SCRIPT_RE.match(path) or path in e2e_helpers:
                direct.add("tests/e2e")
            else:
                return None, f"{path} is in tests/ outside tests/e2e scripts"
            continue
        if path == "link" or top == "link":
            direct.add("link")
            continue
        if top == "apps":
            if len(parts) >= 3 and not parts[1].startswith("."):
                direct.add(f"apps/{parts[1]}")
            else:
                return None, f"{path} has no app module"
            continue
        if len(parts) == 1:
            return None, f"{path} has no module"
        if top in modules:
            direct.add(top)
        else:
            return None, f"{top}/ is not a module in docs/modules.toml"
    return direct, ""


def git_changed_files(root, base, head):
    for label, ref in (("base", base), ("head", head)):
        proc = subprocess.run(
            ["git", "-C", root, "rev-parse", "--verify", "--end-of-options", f"{ref}^{{commit}}"],
            capture_output=True,
            text=True,
        )
        if proc.returncode != 0:
            return None, f"unknown {label} {ref!r}"
    anc = subprocess.run(
        ["git", "-C", root, "merge-base", "--is-ancestor", base, head],
        capture_output=True,
        text=True,
    )
    if anc.returncode == 1:
        return None, f"{base} is not an ancestor of {head}"
    if anc.returncode != 0:
        return None, f"cannot check ancestry of {base} and {head}: {anc.stderr.strip()}"
    diff = subprocess.run(
        ["git", "-C", root, "-c", "core.quotepath=false", "diff", "--name-only", "--no-renames", "-z", f"{base}...{head}"],
        capture_output=True,
    )
    if diff.returncode != 0:
        return None, f"git diff failed: {diff.stderr.decode('utf-8', 'replace').strip()}"
    paths = [p.decode("utf-8", "surrogateescape") for p in diff.stdout.split(b"\0") if p]
    return paths, ""


def expand_affected(direct, rdeps):
    affected = set(direct)
    queue = collections.deque(direct)
    while queue:
        cur = queue.popleft()
        for dep in rdeps.get(cur, ()):
            if dep not in affected:
                affected.add(dep)
                queue.append(dep)
    return sorted(affected)


def parse_args(argv):
    use_json = False
    use_files = False
    positional = []
    i = 0
    while i < len(argv):
        arg = argv[i]
        if arg == "--":
            positional.extend(argv[i + 1 :])
            break
        if arg == "--json":
            use_json = True
        elif arg == "--files":
            use_files = True
        elif arg.startswith("-"):
            return None
        else:
            positional.append(arg)
        i += 1
    if use_files:
        if positional:
            return None
        return use_json, True, None, None
    if not (1 <= len(positional) <= 2):
        return None
    base = positional[0]
    head = positional[1] if len(positional) == 2 else "HEAD"
    return use_json, False, base, head


def emit(use_json, is_all, reason, mods):
    if use_json:
        print(json.dumps({"all": is_all, "reason": reason, "modules": mods}))
    else:
        for mod in mods:
            print(mod)


def main(argv=None):
    parsed = parse_args(sys.argv[1:] if argv is None else argv)
    if parsed is None:
        print("usage: affected.py [--json] (--files | BASE [HEAD])", file=sys.stderr)
        return 2
    use_json, use_files, base, head = parsed
    fallback_mods = None
    try:
        mc = load_module_check()
        root = mc.ROOT
        modules = mc.MODULES
        apps = discover_apps(root)
        fallback_mods = all_modules(modules, apps)
        if use_files:
            paths = [line for line in sys.stdin.read().splitlines() if line.strip()]
        else:
            paths, reason = git_changed_files(root, base, head)
            if paths is None:
                emit(use_json, True, reason, fallback_mods)
                return 0
        e2e_helpers = find_e2e_helpers(root)
        direct, reason = classify_paths(paths, root, modules, apps, e2e_helpers)
        if direct is None:
            emit(use_json, True, reason, fallback_mods)
            return 0
        if not direct:
            emit(use_json, False, "", [])
            return 0
        rdeps = build_reverse_deps(root, mc, modules, apps, list(mc.edges()))
        emit(use_json, False, "", expand_affected(direct, rdeps))
        return 0
    except Exception as exc:
        print(f"affected.py: internal error: {exc}", file=sys.stderr)
        # Without a complete module list, "all" could silently select no CI jobs.
        if fallback_mods is None:
            return 1
        emit(use_json, True, f"internal error: {exc}", fallback_mods)
        return 0


if __name__ == "__main__":
    sys.exit(main())
