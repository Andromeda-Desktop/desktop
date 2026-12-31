#!/usr/bin/env python3

import argparse
from contextlib import ExitStack, contextmanager
from dataclasses import dataclass, field
from datetime import datetime
import fcntl
import hashlib
import multiprocessing
import os
from pathlib import Path
import re
import shutil
import stat
import subprocess
import sys
import tempfile
import time


DAY = 24 * 60 * 60
UID = os.getuid()
FAILURES = (OSError, subprocess.CalledProcessError, RuntimeError)


def command(*args, cwd=None):
    result = subprocess.run(args, cwd=cwd, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    if result.returncode:
        raise RuntimeError(f"{args[0]}: {os.fsdecode(result.stderr).strip() or result.returncode}")
    return os.fsdecode(result.stdout)


def git(root, *args):
    return command("git", "--no-optional-locks", "-C", root, *args)


def worktrees(repo):
    trees = {}
    for record in git(repo, "worktree", "list", "--porcelain", "-z").split("\0\0"):
        if record.startswith("worktree "):
            first, *details = record.split("\0")
            trees[Path(first.removeprefix("worktree "))] = details
    return trees


def linked_worktree(path):
    if not (path / ".git").is_file():
        return None
    trees = worktrees(path)
    main = next(iter(trees))
    if path == main or path not in trees or any(
        line.split(" ", 1)[0] == "locked" for line in trees[path]
    ):
        return None
    if git(path, "status", "--porcelain", "-z", "--untracked-files=all", "--ignore-submodules=none"):
        return None
    # Git ignores the notes there, and `git worktree remove` would delete them unasked.
    if git(path, "status", "--porcelain", "-z", "--ignored=matching", "--", "docs", ".agent"):
        return None
    refs = git(
        path, "for-each-ref", "--format=%(refname)", "--contains=HEAD", "refs/heads/main", "refs/remotes"
    ).splitlines()
    if not any(ref == "refs/heads/main" or ref.startswith("refs/remotes/") for ref in refs):
        return None
    return main


def mounts(proc):
    return {
        Path(re.sub(r"\\([0-7]{3})", lambda m: chr(int(m[1], 8)), line.split()[4]))
        for line in (proc / "self/mountinfo").read_text(errors="surrogateescape").splitlines()
    }


def entries(path):
    try:
        with os.scandir(path) as scan:
            for entry in scan:
                try:
                    yield Path(entry.path), entry.stat(follow_symlinks=False)
                except FileNotFoundError:
                    pass
    except FileNotFoundError:
        pass


def folders(path):
    return [p for p, info in entries(path) if stat.S_ISDIR(info.st_mode)]


def marked(path, test):
    try:
        return test(path.lstat().st_mode)
    except FileNotFoundError:
        return False


def build_kind(path):
    if marked(path / "build.ninja", stat.S_ISREG) or marked(path / "meson-private", stat.S_ISDIR):
        return "build"
    tag = path / "CACHEDIR.TAG"
    if path.name in {"target", "cargo-target"} or marked(path / ".rustc_info.json", stat.S_ISREG):
        if marked(tag, stat.S_ISREG):
            try:
                with tag.open("rb") as contents:
                    if contents.readline(80).rstrip() == b"Signature: 8a477f597d28d172789f06886806bc55":
                        return "cargo"
            except FileNotFoundError:
                pass
    return None


def build_folders(root, excluded):
    for directory, subdirs, files in os.walk(root, onerror=scan_error):
        path = Path(directory)
        subdirs[:] = [name for name in subdirs if name != ".git" and path / name not in excluded]
        has_marker = "build.ninja" in files or "meson-private" in subdirs or "CACHEDIR.TAG" in files
        kind = build_kind(path) if path != root and has_marker else None
        if kind:
            yield path, kind
            subdirs.clear()


def scan_error(error):
    if not isinstance(error, FileNotFoundError):
        raise error


def reusable(root):
    paths = {
        root / "compositor" / name for name in ("build-debug", "build-live", "build-bench", "build-asan")
    }
    paths.update(root / "shell" / name for name in ("build-f7", "build-debug"))
    quiet = root / "tools/quiet.sh"
    if quiet.is_file():
        for module in command("bash", quiet, "modules", cwd=root).split():
            kind, location = command("bash", quiet, "dir", module, cwd=root).strip().split(" ", 1)
            paths.add(root / location / "target" if kind == "cargo" else root / location)
    common = root / "tools/module.just"
    if common.is_file():
        rules = common.read_text()
        mode = re.search(r'^mode\s*:=\s*"([^"]+)"', rules, re.M)
        directory = re.search(r'"([^"/]*\{\{m\}\}[^"/]*)/build\.ninja"', rules)
        if not mode or not directory:
            raise RuntimeError(f"cannot read the default build folder in {common}")
        for name in git(root, "ls-files", "-z", "--", "*justfile").split("\0"):
            justfile = root / name
            if justfile.is_file() and re.search(
                r"^import\s+['\"][^'\"]*tools/module\.just['\"]", justfile.read_text(), re.M
            ):
                paths.add(justfile.parent / directory[1].replace("{{m}}", mode[1]))
    return paths


@dataclass
class Usage:
    size: int = 0
    newest: float = 0

    def add(self, size, newest):
        self.size += size
        self.newest = max(self.newest, newest)


@dataclass
class Tree:
    usage: dict = field(default_factory=dict)
    newest: float = 0
    repos: set = field(default_factory=set)
    locks: set = field(default_factory=set)
    unsafe: str = ""

    @property
    def size(self):
        return sum(part.size for part in self.usage.values())


# An unpacked archive keeps its old dates; the change time says when the file came here.
def arrived(info):
    return max(info.st_mtime, info.st_ctime)


def measure(job):
    root, kind, mounted, *lock_scan = job
    tree = Tree()
    try:
        info = root.lstat()
        if not stat.S_ISDIR(info.st_mode) or root in mounted:
            tree.unsafe = f"symlink, mount or non-directory: {root}"
            return tree
        mount_names = {str(path) for path in mounted if path.is_relative_to(root)}
        pending = [(str(root), info, kind)]
        while pending:
            path, item, category = pending.pop()
            name = os.path.basename(path)
            if path in mount_names or item.st_dev != info.st_dev:
                tree.unsafe = f"mount: {path}"
                continue
            if item.st_uid != UID:
                tree.unsafe = f"owned by uid {item.st_uid}: {path}"
            if not stat.S_ISDIR(item.st_mode):
                tree.newest = max(tree.newest, arrived(item))
                used = max(item.st_atime, item.st_mtime)
            else:
                used = 0
                if lock_scan:
                    tmp, existing = lock_scan
                    lock = directory_lock(path, tmp)
                    if lock in existing:
                        tree.locks.add(lock)
                if category == "build" and name in {"target", "cargo-target"} and build_kind(Path(path)) == "cargo":
                    category = "cargo"
                try:
                    with os.scandir(path) as children:
                        for child in children:
                            try:
                                child_info = child.stat(follow_symlinks=False)
                            except FileNotFoundError:
                                continue
                            pending.append((child.path, child_info, category))
                except FileNotFoundError:
                    pass
            if name == ".git":
                tree.repos.add(Path(path).parent)
            elif name == "HEAD" and not Path(path).parent.name == ".git" and (Path(path).parent / "objects").is_dir():
                tree.repos.add(Path(path).parent)
            if category not in tree.usage:
                tree.usage[category] = Usage()
            tree.usage[category].add(item.st_blocks * 512, used)
        tree.newest = tree.newest or info.st_mtime
    except FileNotFoundError:
        pass
    except OSError as error:
        tree.unsafe = str(error)
    return tree


def measure_batch(connection, jobs):
    with connection:
        connection.send([measure(job) for job in jobs])


def measure_all(jobs):
    context = multiprocessing.get_context("fork")
    count = min(len(jobs), 8, os.cpu_count() or 1)
    results = [None] * len(jobs)
    with ExitStack() as stack:
        batches = []
        for slot in range(count):
            reader, writer = context.Pipe(duplex=False)
            worker = context.Process(target=measure_batch, args=(writer, jobs[slot::count]))
            with writer:
                worker.start()
            stack.callback(worker.join)
            stack.enter_context(reader)
            batches.append(reader)
        for slot, reader in enumerate(batches):
            try:
                results[slot::count] = reader.recv()
            except EOFError:
                raise RuntimeError("folder measurement failed") from None
    return results


def size_text(size):
    if size >= 1_000_000_000:
        return f"{size / 1_000_000_000:.2f} GB"
    if size >= 1_000_000:
        return f"{size / 1_000_000:.2f} MB"
    return f"{size / 1000:.1f} kB"


def report(builds, agents, tmp, mounted):
    totals = {kind: Usage() for kind in ("build", "cargo", "ccache", "agent", "test")}
    cache_limit = "unavailable"
    cache_jobs = []
    try:
        config = dict(re.findall(r"^\([^\n]*?\) (\w+) = (.*)$", command("ccache", "--show-config"), re.M))
        cache = Path(config["cache_dir"]).resolve()
        cache_limit = config["max_size"]
        cache_jobs = [(path, "ccache", mounted) for path in folders(cache)]
        for _, info in entries(cache):
            if not stat.S_ISDIR(info.st_mode):
                totals["ccache"].add(info.st_blocks * 512, max(info.st_atime, info.st_mtime))
    except (*FAILURES, KeyError) as error:
        print(f"ccache: {error}", file=sys.stderr)
    tests = [
        path for path in folders(tmp)
        if re.fullmatch(r"andromeda(?:-.+)?-(?:build|test|e2e)", path.name)
    ]
    quiet_tmp = os.environ.get("QUIET_TMP")
    if quiet_tmp:
        tests.extend(Path(f"{quiet_tmp}-{kind}").absolute() for kind in ("build", "test"))
    jobs = [(path, kind, mounted) for path, kind in builds.items()]
    jobs += [(path, "agent", mounted) for path in agents]
    jobs += [(path, "test", mounted) for path in sorted(set(tests))]
    jobs += cache_jobs
    for (path, _, _), tree in zip(jobs, measure_all(jobs)):
        if tree.unsafe:
            print(f"{path}: {tree.unsafe}", file=sys.stderr)
        for kind, usage in tree.usage.items():
            totals[kind].add(usage.size, usage.newest)
    combined = Usage()
    for kind in ("build", "cargo"):
        combined.add(totals[kind].size, totals[kind].newest)
    for label, usage, limit in (
        ("Build folders", totals["build"], "15 GB"),
        ("Cargo outputs", totals["cargo"], "23 GB including build folders"),
        ("Build + Cargo", combined, "23 GB"),
        ("Compiler cache", totals["ccache"], cache_limit),
        ("Agent work", totals["agent"], "15 GB"),
        ("Build/test leftovers", totals["test"], "none"),
    ):
        newest = datetime.fromtimestamp(usage.newest).astimezone().isoformat(timespec="seconds") if usage.newest else "—"
        print(f"{label}: {size_text(usage.size)} | newest use {newest} | limit {limit}")
    return 0


def process_paths(proc):
    paths = set()
    hidden = []
    closed = False
    for line in (proc / "self/mountinfo").read_text(errors="surrogateescape").splitlines():
        if line.split()[4] != str(proc):
            continue
        if re.search(r"(?:,| )hidepid=(?:2|4|invisible|ptraceable)(?:,|$)", line):
            hidden.append(f"{proc} hides other users' processes")
    for pid in proc.iterdir():
        if not pid.name.isdecimal() or pid.name == str(os.getpid()):
            continue
        try:
            links = [pid / "cwd", pid / "exe"]
            try:
                links.extend((pid / "fd").iterdir())
            except FileNotFoundError:
                pass
            for link in links:
                try:
                    target = os.readlink(link)
                except FileNotFoundError:
                    continue
                if target.startswith("/"):
                    paths.add(Path(target))
                    paths.add(Path(target.removesuffix(" (deleted)")))
            with (pid / "maps").open(errors="surrogateescape") as maps_file:
                for line in maps_file:
                    fields = line.rstrip("\n").split(None, 5)
                    if len(fields) == 6 and fields[5].startswith("/"):
                        target = fields[5].replace(r"\012", "\n")
                        paths.add(Path(target))
                        paths.add(Path(target.removesuffix(" (deleted)")))
        except (FileNotFoundError, ProcessLookupError):
            continue
        except OSError:
            try:
                # Kernel threads have no command line and use no files of ours.
                closed |= bool((pid / "cmdline").read_bytes())
            except (FileNotFoundError, ProcessLookupError):
                continue
    return paths, hidden, closed


class Protected(Exception):
    pass


@contextmanager
def locks(paths, apply):
    with ExitStack() as stack:
        for path in sorted(set(paths)):
            try:
                flags = os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK
                fd = os.open(path, flags | (os.O_CREAT if apply else 0), 0o600)
            except FileNotFoundError:
                continue
            stack.callback(os.close, fd)
            info = os.fstat(fd)
            if not stat.S_ISREG(info.st_mode) or info.st_uid != UID:
                raise Protected(f"unsafe build lock {path}")
            try:
                fcntl.flock(fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
            except BlockingIOError:
                raise Protected(f"held build lock {path}") from None
        yield


def lock_paths(build, tmp, f7_id=""):
    paths = [directory_lock(build, tmp)]
    if build.name == "build" and (build.parent / "tools/f7.sh").exists():
        paths.append(tmp / f"build-f7{f7_id}.lock")
        if "F7_LOCK" in os.environ:
            paths.append(build.parent / os.environ["F7_LOCK"])
    return paths


def directory_lock(path, tmp):
    digest = hashlib.md5(os.fsencode(path), usedforsecurity=False).hexdigest()[:16]
    return tmp / f"desktop-build-dir.{digest}.lock"


def check_path(path, mounted):
    info = path.lstat()
    if stat.S_ISLNK(info.st_mode) or path.resolve(strict=True) != path:
        raise Protected("symlink in path")
    if any(mount == path or mount.is_relative_to(path) for mount in mounted):
        raise Protected("contains a mount")
    if info.st_uid != UID:
        raise Protected(f"owned by uid {info.st_uid}")
    return info


def check_use(path, running, newest):
    paths, hidden, closed = running
    if hidden:
        raise Protected(f"cannot inspect /proc ({', '.join(hidden)})")
    if any(opened.is_relative_to(path) for opened in paths):
        raise Protected("in use by a running process")
    # What a container, a system service or a program with extra rights has open is not visible, but a folder it works in
    # changes.
    if closed and newest >= time.time() - DAY:
        raise Protected("changed within a day, and some processes cannot be inspected")


def tracked(path):
    result = subprocess.run(
        ["git", "--no-optional-locks", "-C", path.parent, "rev-parse", "--show-toplevel"],
        stdout=subprocess.PIPE, stderr=subprocess.PIPE,
        env={**os.environ, "LC_ALL": "C"},
    )
    if result.returncode:
        if b"not a git repository" in result.stderr:
            return set()
        raise RuntimeError(os.fsdecode(result.stderr).strip())
    repo = Path(os.fsdecode(result.stdout).removesuffix("\n"))
    relative = path.relative_to(repo)
    return {
        repo / name for name in git(repo, "ls-files", "-z", "--", f":(literal){relative}").split("\0")
        if name
    }


def ninja_dead(build):
    manifest = build / "build.ninja"
    if not marked(manifest, stat.S_ISREG):
        return []
    if not marked(build / ".ninja_log", stat.S_ISREG):
        return []
    with tempfile.TemporaryDirectory(prefix="artifact-gc-") as tmp_name:
        scratch = Path(tmp_name)
        shutil.copyfile(build / ".ninja_log", scratch / ".ninja_log")
        # Ninja can rewrite an obsolete log even in dry-run mode.
        (scratch / "build.ninja").write_text(
            "include build.ninja\nbuilddir = " + str(scratch).replace("$", "$$") + "\n"
        )
        output = command("ninja", "-n", "-f", scratch / "build.ninja", "-t", "cleandead", cwd=build)
        listed = [line.removeprefix("Remove ") for line in output.split("\n") if line.startswith("Remove ")]
        log_paths = {
            fields[3] for line in os.fsdecode((build / ".ninja_log").read_bytes()).split("\n")
            if len(fields := line.split("\t")) == 5
        }
    return sorted({
        path for name in listed if name in log_paths
        if (path := Path(os.path.abspath(build / name))) != build and path.is_relative_to(build)
    })


def full_folder(path, kind, tree, cutoff):
    if tree.unsafe:
        raise Protected(tree.unsafe)
    if kind == "agent":
        if tree.newest >= cutoff:
            raise Protected("newest file is less than three days old")
        if tree.repos:
            if tree.repos == {path} and not tracked(path) and (owner := linked_worktree(path)):
                return owner
            raise Protected("contains a repository or a protected worktree")
    elif not build_kind(path) or tree.repos:
        raise Protected("missing build markers or contains a repository")
    elif tree.newest >= cutoff:
        raise Protected("used within seven days")
    if tracked(path):
        raise Protected("contains tracked files")
    return None


def say(path, message, size=None):
    if size is None:
        print(f"Keep {str(path)!r} ({message})", flush=True)
    else:
        print(f"Remove {str(path)!r} ({size_text(size)}; {message})", flush=True)


def same_path(path, info, mounted):
    current = check_path(path, mounted)
    if (current.st_dev, current.st_ino, current.st_ctime_ns) != (
        info.st_dev, info.st_ino, info.st_ctime_ns
    ):
        raise Protected("path changed during scan")


def remove_path(path, info):
    flags = os.O_RDONLY | os.O_DIRECTORY | os.O_NOFOLLOW
    with ExitStack() as opened:
        directory = os.open(path.anchor, flags)
        opened.callback(os.close, directory)
        for part in path.parent.parts[1:]:
            directory = os.open(part, flags, dir_fd=directory)
            opened.callback(os.close, directory)
        current = os.stat(path.name, dir_fd=directory, follow_symlinks=False)
        if (current.st_dev, current.st_ino, current.st_ctime_ns) != (
            info.st_dev, info.st_ino, info.st_ctime_ns
        ):
            raise Protected("path changed before removal")
        if stat.S_ISDIR(info.st_mode):
            shutil.rmtree(path.name, dir_fd=directory)
        else:
            os.unlink(path.name, dir_fd=directory)


def clean_dead(build, mounted, running, apply, proc):
    tracked_files = tracked(build)
    failed = False
    for path in ninja_dead(build):
        try:
            info = check_path(path, mounted)
            if not stat.S_ISREG(info.st_mode) or path in tracked_files or any(
                os.path.lexists(parent / ".git") for parent in path.parents if parent.is_relative_to(build)
            ):
                continue
            if apply:
                same_path(path, info, mounts(proc))
                if tracked(path):
                    continue
                check_use(build, process_paths(proc), arrived(info))
            else:
                check_use(path, running, arrived(info))
            say(path, "output absent from build.ninja", info.st_blocks * 512)
            if apply:
                remove_path(path, info)
        except FileNotFoundError:
            continue
        except Protected as error:
            say(path, error)
        except FAILURES as error:
            print(f"{path}: {error}", file=sys.stderr)
            failed = True
    return failed


def collect(repo, builds, agents, mounted, tmp, proc, apply):
    keep = reusable(repo)
    now = time.time()
    cutoffs = {"agent": now - 3 * DAY, "build": now - 7 * DAY, "cargo": now - 7 * DAY}
    existing = set(tmp.glob("desktop-build-dir.*.lock"))
    jobs = [(path, "agent", mounted, tmp, existing) for path in agents]
    agent_trees = dict(zip(agents, measure_all(jobs)))
    registered = worktrees(repo)
    nested = {
        path for tree in agent_trees.values() for path in tree.repos
        if path not in agent_trees and path != repo and (path in registered or (path / ".git").is_file())
    }
    nested_jobs = [(path, "agent", mounted, tmp, existing) for path in sorted(nested)]
    agent_trees.update(zip(sorted(nested), measure_all(nested_jobs)))
    running = process_paths(proc)
    if running[1]:
        print(f"Cannot inspect /proc: {', '.join(running[1])}. Leaving all candidates.", file=sys.stderr)
        return 0
    failed = False
    for path in sorted(builds.keys() | agent_trees.keys()):
        kind = builds.get(path, "agent")
        tree = agent_trees.get(path)
        if path == repo or (kind == "agent" and tree.newest >= cutoffs[kind]):
            continue
        try:
            info = check_path(path, mounted)
            check_use(path, running, 0)
            if kind == "agent":
                f7_id = ""
                if (path / ".git").is_file():
                    f7_id = "-" + Path(git(path, "rev-parse", "--absolute-git-dir").strip()).name
                paths = tree.locks | set(lock_paths(path / "build", tmp, f7_id))
            else:
                paths = lock_paths(path, tmp)
            with locks(paths, apply and kind != "agent"):
                if path in keep:
                    failed |= clean_dead(path, mounted, running, apply, proc)
                    continue
                try:
                    if tree is None:
                        tree = measure((path, kind, mounted, tmp, existing))
                    owner = full_folder(path, kind, tree, cutoffs[kind])
                    check_use(path, running, tree.newest)
                except Protected as error:
                    say(path, error)
                    if kind == "build":
                        failed |= clean_dead(path, mounted, running, apply, proc)
                    continue
                if apply:
                    fresh_mounts = mounts(proc)
                    current = measure((path, kind, fresh_mounts, tmp, set(tmp.glob("desktop-build-dir.*.lock"))))
                    if full_folder(path, kind, current, cutoffs[kind]) != owner:
                        raise Protected("repository changed during scan")
                    check_use(path, process_paths(proc), current.newest)
                    same_path(path, info, mounts(proc))
                reason = {
                    "agent": "newest file is older than three days",
                    "build": "build folder unused for seven days",
                    "cargo": "Cargo output folder unused for seven days",
                }[kind]
                with locks((current if apply else tree).locks - set(paths), False):
                    say(path, reason, tree.size)
                    if apply and owner:
                        git(owner, "worktree", "remove", "--", path)
                    elif apply:
                        remove_path(path, info)
        except FileNotFoundError:
            continue
        except Protected as error:
            say(path, error)
        except FAILURES as error:
            print(f"{path}: {error}", file=sys.stderr)
            failed = True
    return int(failed)


def main(argv=None, *, checkout=None, agent=Path("/var/tmp/agent"), tmp=Path("/tmp"), proc=Path("/proc")):
    parser = argparse.ArgumentParser(description="Report or remove local build and agent artifacts.")
    commands = parser.add_subparsers(dest="command", required=True)
    commands.add_parser("report")
    commands.add_parser("gc").add_argument("--apply", action="store_true")
    args = parser.parse_args(argv)
    try:
        checkout = checkout or Path(__file__).resolve().parents[1]
        trees = worktrees(checkout)
        repo = next(iter(trees)).resolve(strict=True)
        mounted = mounts(proc)
        builds = dict(build_folders(repo, mounted | (set(trees) - {repo})))
        agents = sorted(folders(agent))
        if args.command == "report":
            return report(builds, agents, tmp, mounted)
        return collect(repo, builds, agents, mounted, tmp, proc, args.apply)
    except FAILURES as error:
        print(error, file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
