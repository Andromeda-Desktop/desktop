#!/usr/bin/env python3

from contextlib import contextmanager, redirect_stderr, redirect_stdout
import fcntl
import importlib.util
import io
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import time
from types import SimpleNamespace
import unittest
from unittest.mock import patch


TOOLS = Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location("artifact_gc", TOOLS / "artifact-gc.py")
gc = importlib.util.module_from_spec(spec)
sys.modules[spec.name] = gc
spec.loader.exec_module(gc)


def write(path, data="fixture\n"):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(data)
    return path


class GarbageCollection(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        with tempfile.TemporaryDirectory(prefix="artifact-gc-log-version-") as tmp:
            build = Path(tmp)
            write(build / "build.ninja", "build live: phony\n")
            write(build / "stale")
            for version in range(7, 4, -1):
                write(build / ".ninja_log", f"# ninja log v{version}\n0\t0\t0\tstale\t123\n")
                if gc.ninja_dead(build) == [build / "stale"]:
                    cls.log_version = version
                    break
            else:
                raise RuntimeError("Ninja did not accept a test build log")

    def setUp(self):
        scratch = tempfile.TemporaryDirectory(prefix="artifact-gc-test-")
        self.addCleanup(scratch.cleanup)
        self.root = Path(scratch.name).resolve()
        self.agent = self.root / "agent"
        self.main = self.agent / "main-checkout"
        self.main.mkdir(parents=True)
        self.tmp = self.root / "tmp"
        self.tmp.mkdir()
        self.proc = self.root / "proc"
        self.mountinfo = write(self.proc / "self/mountinfo", "")
        self.aged, self.fresh = set(), []
        arrived = gc.arrived
        clock = patch.object(gc, "arrived", lambda info: info.st_mtime if info.st_ino in self.aged else arrived(info))
        clock.start()
        self.addCleanup(clock.stop)
        self.git("init", "-q", "-b", "main")
        self.git("config", "user.name", "Artifact GC Test")
        self.git("config", "maintenance.auto", "false")
        self.git("config", "user.email", "gc@example.invalid")
        write(self.main / "source")
        write(self.main / "tracked-build/build.ninja", "build live: phony\n")
        write(self.main / "tracked-build/precious")
        self.git("add", ".")
        self.git("commit", "-qm", "Initial files")

    def git(self, *args, repo=None):
        return gc.git(repo or self.main, *args)

    def run_gc(self, *args, checkout=None):
        self.old(self.main, self.fresh)
        out, errors = io.StringIO(), io.StringIO()
        with redirect_stdout(out), redirect_stderr(errors):
            rc = gc.main(
                ["gc", *args], checkout=checkout or self.main, agent=self.agent,
                tmp=self.tmp, proc=self.proc,
            )
        return rc, out.getvalue(), errors.getvalue()

    def build(self, name):
        build = self.main / name
        write(build / "build.ninja", "build live: phony\n")
        return build

    def old(self, path, but=()):
        past = time.time() - 8 * gc.DAY
        for child in (*path.rglob("*"), path):
            if not child.is_symlink() and not any(child.is_relative_to(fresh) for fresh in but):
                os.utime(child, (past, past))
                self.aged.add(child.lstat().st_ino)
        return path

    def worktree(self, name, change=None):
        path = self.agent / name
        self.git("worktree", "add", "-qb", name.replace("/", "-"), path)
        if change:
            change(path)
        return self.old(path)

    def dead_outputs(self, build, names):
        write(build / ".ninja_log", f"# ninja log v{self.log_version}\n" + "".join(
            f"0\t0\t0\t{name}\t123\n" for name in names
        ))

    def test_preview_and_apply(self):
        old_build = self.build("old-build")
        unmarked = write(self.main / "build-unmarked/notes")
        marked_cargo = write(
            self.main / "crate/target/CACHEDIR.TAG", "Signature: 8a477f597d28d172789f06886806bc55\n"
        ).parent
        unmarked_cargo = write(self.main / "plain/target/file")
        meson_only = self.main / "meson-only"
        (meson_only / "meson-private").mkdir(parents=True)
        reused = self.build("shell/build-f7")
        stale = write(reused / "old output")
        live = write(reused / "live")
        unlogged = write(reused / "not in the Ninja log")
        external = write(self.main / "outside")
        (reused / "link").symlink_to(external)
        (reused / "linked-dir").symlink_to(self.main, target_is_directory=True)
        external_build = write(self.root / "external-build/build.ninja", "build live: phony\n").parent
        (self.main / "linked-build").symlink_to(external_build, target_is_directory=True)
        self.dead_outputs(reused, ["old output", "live", "link", "linked-dir/outside", str(external)])
        tracked = self.main / "tracked-build"
        self.dead_outputs(tracked, ["precious"])
        aged = self.old(write(self.agent / "expired/output").parent)
        new = write(self.agent / "new/output").parent
        merged = self.worktree("task/merged")
        checkout = self.worktree("checkout", lambda path: write(path / "untracked"))
        protected = [
            unmarked, unmarked_cargo, live, unlogged, external, external_build, tracked / "precious", new, checkout,
        ]
        removed = [old_build, marked_cargo, meson_only, stale, aged, merged]
        before = self.git("worktree", "list", "--porcelain")

        rc, preview, errors = self.run_gc(checkout=checkout)
        self.assertEqual((rc, errors), (0, ""))
        self.assertTrue(all(p.exists() for p in removed + protected))
        self.assertEqual(self.git("worktree", "list", "--porcelain"), before)
        expected = {f"Remove {str(p)!r}" for p in removed}
        self.assertEqual({line.split(" (")[0] for line in preview.splitlines() if line.startswith("Remove ")}, expected)
        rc, applied, errors = self.run_gc("--apply", checkout=checkout)
        self.assertEqual((rc, errors), (0, ""))
        self.assertEqual(applied, preview)
        self.assertTrue(all(p.exists() for p in protected))
        self.assertTrue(all(not p.exists() for p in removed))
        self.assertNotIn(str(merged), self.git("worktree", "list", "--porcelain"))
        self.assertTrue((self.main / "linked-build").is_symlink())

    def test_worktree_protections(self):
        dirty = self.worktree("dirty", lambda path: write(path / "source", "updated"))
        untracked = self.worktree("untracked", lambda path: write(path / "notes"))
        locked = self.worktree("locked")
        self.git("worktree", "lock", "--reason", "keep it", locked)

        def commit(path):
            write(path / "source", "unpublished work")
            self.git("commit", "-qam", f"Commit in {path.name}", repo=path)

        private = self.worktree("private", commit)
        remote = self.worktree("remote", commit)
        self.git("update-ref", "refs/remotes/origin/topic", "remote")
        self.old(self.main)
        rc, out, errors = self.run_gc("--apply")
        self.assertEqual((rc, errors), (0, ""))
        self.assertTrue(all(path.exists() for path in (dirty, untracked, locked, private, self.main)))
        self.assertFalse(remote.exists(), out)

    def test_ignored_notes_and_fresh_archives_stay(self):
        write(self.main / ".gitignore", ".agent/\ndocs/*.md\nbuild/\n")
        self.git("add", ".gitignore")
        self.git("commit", "-qm", "Ignore notes")
        notes = self.worktree("notes", lambda path: write(path / "docs/plan.md"))
        task = self.worktree("task-notes", lambda path: write(path / ".agent/TASK.md"))
        built = self.worktree("built", lambda path: write(path / "build/output"))
        for path in (notes, task, built):
            self.old(path)
        archive = self.agent / "archive"
        unpacked = write(archive / "source")
        past = time.time() - 4 * gc.DAY
        os.utime(unpacked, (past, past))
        os.utime(archive, (past, past))
        rc, out, errors = self.run_gc("--apply")
        self.assertEqual((rc, errors), (0, ""))
        self.assertEqual([p.exists() for p in (notes, task, archive, built)], [True, True, True, False], out)

    def test_shared_recipe_controls_reuse(self):
        shutil.copyfile(TOOLS / "module.just", write(self.main / "tools/module.just"))
        module = write(self.main / "other/justfile", "import '../tools/module.just'\n")
        self.git("add", module)
        debug = self.build("other/build-debug")
        obsolete = self.build("other/build-unused")
        rc, out, errors = self.run_gc("--apply")
        self.assertEqual((rc, errors), (0, ""))
        self.assertTrue(debug.exists())
        self.assertFalse(obsolete.exists(), out)

    def test_old_ninja_log_is_read_only(self):
        build = self.build("compositor/build-debug")
        log = write(build / ".ninja_log", "# ninja log v1\n")
        rc, out, errors = self.run_gc()
        self.assertEqual((rc, errors), (0, ""))
        self.assertNotIn("Remove ", out)
        self.assertEqual(log.read_text(), "# ninja log v1\n")

    def test_live_cwd_open_file_and_mapping(self):
        working = self.build("cwd-build")
        opened = write(self.build("open-build") / "open")
        mapped = write(self.build("mapped-build") / "mapped")
        free = self.build("free-build")
        with subprocess.Popen(
            [sys.executable, "-c",
             "import ctypes, sys; a = open(sys.argv[1]); "
             "b = open(sys.argv[2], 'rb'); lib = ctypes.CDLL(None); lib.mmap.restype = ctypes.c_void_p; "
             "assert lib.mmap(None, 1, 1, 2, b.fileno(), ctypes.c_long(0)) != ctypes.c_void_p(-1).value; "
             "b.close(); print('ready', flush=True); sys.stdin.read()", opened, mapped],
            cwd=working, stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True,
        ) as child:
            try:
                self.assertEqual(child.stdout.readline().strip(), "ready")
                (self.proc / str(child.pid)).symlink_to(Path("/proc") / str(child.pid), target_is_directory=True)
                rc, out, errors = self.run_gc("--apply")
                self.assertEqual((rc, errors), (0, ""))
            finally:
                child.stdin.close()
        self.assertTrue(all(path.exists() for path in (working, opened, mapped)))
        self.assertFalse(free.exists(), out)

    def test_hidden_processes_keep_candidates(self):
        old_build = self.old(self.build("unused"))
        write(self.mountinfo, f"1 2 0:1 / {self.proc} rw - proc proc rw,hidepid=2\n")
        rc, out, errors = self.run_gc("--apply")
        self.assertEqual((rc, out), (0, ""))
        self.assertIn("Cannot inspect /proc", errors)
        self.assertTrue(old_build.exists())

    def test_a_build_folder_in_use_this_week_stays(self):
        used, idle = self.build("crate/target-new"), self.build("crate/target-old")
        self.fresh.append(used)
        rc, out, errors = self.run_gc("--apply")
        self.assertEqual((rc, errors), (0, ""))
        self.assertEqual((used.exists(), idle.exists()), (True, False), out)

    def test_closed_processes_keep_fresh_outputs(self):
        for command, fresh_stays in (("", False), ("dockerd", True)):
            with self.subTest(command=command):
                reused = self.build("shell/build-f7")
                idle, fresh = write(reused / "idle"), write(reused / "fresh")
                self.fresh.append(fresh)
                self.dead_outputs(reused, ["idle", "fresh"])
                pid = self.proc / "999999"
                maps = write(pid / "maps", "")
                write(pid / "cmdline", command)
                real_open = Path.open

                def open_path(path, *args, **kwargs):
                    if path == maps:
                        raise PermissionError(13, "Permission denied", path)
                    return real_open(path, *args, **kwargs)

                with patch.object(Path, "open", open_path):
                    rc, out, errors = self.run_gc("--apply")
                self.assertEqual((rc, errors), (0, ""))
                self.assertEqual((idle.exists(), fresh.exists()), (False, fresh_stays), out)

    def test_held_locks(self):
        build = self.build("unused")
        f7 = self.build("shell/build-f7")
        file = write(f7 / "stale")
        self.dead_outputs(f7, ["stale"])
        nested = write(self.agent / "locked-agent/staging/output").parent
        expired = self.old(nested.parent)
        with (
            write(gc.directory_lock(build, self.tmp)).open() as one,
            write(self.tmp / "build-f7.lock").open() as two,
            write(gc.directory_lock(nested, self.tmp)).open() as three,
        ):
            for fd in (one, two, three):
                fcntl.flock(fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
            rc, out, errors = self.run_gc("--apply")
        self.assertEqual((rc, errors), (0, ""))
        self.assertEqual(out.count("held build lock"), 3)
        self.assertTrue(build.exists())
        self.assertTrue(file.exists())
        self.assertTrue(expired.exists())

    def test_nested_mount_and_foreign_owner(self):
        mounted_root = self.build("mounted-root")
        mounted_child = self.build("mounted-child")
        (mounted_child / "mount").mkdir()
        foreign_root = self.build("foreign-owner")
        foreign_file = write(foreign_root / "file")
        mounts = (mounted_root, mounted_child / "mount")
        write(self.mountinfo, "".join(f"1 2 0:1 / {path} rw - tmpfs tmpfs rw\n" for path in mounts))
        real_scandir = os.scandir

        class Foreign:
            def __init__(self, entry):
                self.entry = entry

            def __getattr__(self, name):
                return getattr(self.entry, name)

            def stat(self, *, follow_symlinks):
                info = self.entry.stat(follow_symlinks=follow_symlinks)
                return SimpleNamespace(
                    st_mode=info.st_mode, st_dev=info.st_dev, st_mtime=info.st_mtime,
                    st_ctime=info.st_ctime, st_ino=info.st_ino, st_atime=info.st_atime, st_blocks=info.st_blocks, st_uid=gc.UID + 1,
                )

        @contextmanager
        def scandir(path):
            with real_scandir(path) as children:
                yield (Foreign(child) if child.path == str(foreign_file) else child for child in children)

        with patch.object(gc.os, "scandir", scandir):
            rc, out, errors = self.run_gc("--apply")
        self.assertEqual((rc, errors), (0, ""))
        self.assertTrue(all(path.exists() for path in (mounted_root, mounted_child, foreign_file)), out)

    def test_failed_removal_continues_and_vanished_output_is_ignored(self):
        failing = self.build("a-fails")
        free = self.build("b-removes")
        retained = self.build("shell/build-debug")
        self.dead_outputs(retained, ["vanished"])
        real_remove = shutil.rmtree

        def remove(path, *args, **kwargs):
            if path == failing.name:
                raise PermissionError("fixture removal refused")
            return real_remove(path, *args, **kwargs)

        with patch.object(shutil, "rmtree", remove):
            rc, out, errors = self.run_gc("--apply")
        self.assertEqual(rc, 1)
        self.assertIn("fixture removal refused", errors)
        self.assertTrue(failing.exists())
        self.assertFalse(free.exists(), out)
        self.assertNotIn("vanished", out)


if __name__ == "__main__":
    unittest.main()
