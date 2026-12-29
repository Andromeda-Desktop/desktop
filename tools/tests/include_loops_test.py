#!/usr/bin/env python3
"""Tests for tools/include-loops.py on a temporary source tree."""

import importlib.util
import io
import sys
import tempfile
from contextlib import redirect_stdout
from pathlib import Path

TOOLS = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(TOOLS))

spec = importlib.util.spec_from_file_location("include_loops", TOOLS / "include-loops.py")
assert spec and spec.loader
mod = importlib.util.module_from_spec(spec)
spec.loader.exec_module(mod)


def write(path: Path, text: str) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(text, encoding="utf-8")


def run(root: Path, allow: Path, trees, flags: list[str], part_trees=()) -> tuple[int, str]:
    buf = io.StringIO()
    with redirect_stdout(buf):
        rc = mod.main(flags, root=root, allow=allow, trees=trees, part_trees=part_trees)
    return rc, buf.getvalue()


def main() -> int:
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        allow = root / "include-loops-allow.txt"
        trees = (("mod", "mod/src", "(root)", ()),)
        src = root / "mod/src"

        # Symlinked external folder (like motion) and file (like core/log.h) must not create edges.
        ext = root / "motion"
        write(ext / "ease.h", '#include "a/a.h"\n')
        write(src / "a/a.h", '#include "motion/ease.h"\n#include "b/b.h"\n')
        write(src / "b/b.h", '#include "motion/ease.h"\n')
        (src / "motion").symlink_to(ext)
        ext_file = root / "protocol/log.h"
        write(ext_file, '#include "a/a.h"\n')
        (src / "b/log.h").symlink_to(ext_file)

        rc, out = run(root, allow, trees, ["--update"])
        assert rc == 0 and "0 loops" in out, (rc, out)

        # New loop fails and --update refuses to record it.
        write(src / "b/b.h", '#include "a/a.h"\n')
        rc, out = run(root, allow, trees, [])
        assert rc == 1 and "new loop" in out, (rc, out)
        before = allow.read_text(encoding="utf-8")
        rc, out = run(root, allow, trees, ["--update"])
        assert rc == 1 and "new loop" in out and allow.read_text(encoding="utf-8") == before, (rc, out)

        # Record a baseline with one 2-component loop {a, b} and one 2-component loop {c, d}.
        write(src / "c/c.h", '#include "d/d.h"\n')
        write(src / "d/d.h", '#include "c/c.h"\n')
        allow.unlink()
        rc, out = run(root, allow, trees, ["--update"])
        assert rc == 0 and "2 loops (mod 2, 2)" in out, (rc, out)
        rc, out = run(root, allow, trees, [])
        assert rc == 0 and "ok" in out, (rc, out)

        # Growth: e joins {a, b}; check fails and --update refuses without touching the allowlist.
        write(src / "b/b.h", '#include "e/e.h"\n')
        write(src / "e/e.h", '#include "a/a.h"\n')
        before = allow.read_text(encoding="utf-8")
        rc, out = run(root, allow, trees, [])
        assert rc == 1 and "loop grew" in out and "added e" in out, (rc, out)
        rc, out = run(root, allow, trees, ["--update"])
        assert rc == 1 and allow.read_text(encoding="utf-8") == before, (rc, out)

        # Merge: {a, b, e} and {c, d} collapse into one loop; check fails and --update refuses.
        write(src / "b/b.h", '#include "c/c.h"\n')
        write(src / "d/d.h", '#include "a/a.h"\n#include "c/c.h"\n')
        write(src / "e/e.h", "")
        rc, out = run(root, allow, trees, [])
        assert rc == 1 and "loops merged" in out, (rc, out)
        rc, out = run(root, allow, trees, ["--update"])
        assert rc == 1 and allow.read_text(encoding="utf-8") == before, (rc, out)

        # --print reports cuts for active loops.
        rc, out = run(root, allow, trees, ["--print"])
        assert rc == 0 and "cut " in out and "->" in out, (rc, out)

        # Shrink: break {c, d} while keeping {a, b}; check asks for --update and --update writes it.
        write(src / "b/b.h", '#include "a/a.h"\n')
        write(src / "d/d.h", "")
        rc, out = run(root, allow, trees, [])
        assert rc == 1 and "--update" in out, (rc, out)
        rc, out = run(root, allow, trees, ["--update"])
        assert rc == 0 and "1 loops (mod 2)" in out, (rc, out)
        rc, out = run(root, allow, trees, [])
        assert rc == 0 and "ok" in out, (rc, out)

    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        allow = root / "allow.txt"
        parts = (("files", "mod/src"),)
        src = root / "mod/src"

        # One folder, no folder loop: the extra source file of `cursor` closes a loop between classes.
        write(src / "a/cursor.h", "")
        write(src / "a/cursor_touch.cpp", '#include "a/seat.h"\n')
        write(src / "a/seat.h", "")
        rc, out = run(root, allow, (), ["--update"], parts)
        assert rc == 0 and "0 loops" in out, (rc, out)
        write(src / "a/seat.cpp", '#include "a/cursor.h"\n')
        rc, out = run(root, allow, (), [], parts)
        assert rc == 1 and "new loop (2): cursor, seat" in out, (rc, out)

        # A move to another folder changes no loop.
        allow.unlink()
        rc, out = run(root, allow, (), ["--update"], parts)
        assert rc == 0 and "files 2" in out, (rc, out)
        for name in ("seat.h", "seat.cpp"):
            (src / "b").mkdir(exist_ok=True)
            (src / "a" / name).rename(src / "b" / name)
        write(src / "a/cursor_touch.cpp", '#include "b/seat.h"\n')
        rc, out = run(root, allow, (), [], parts)
        assert rc == 0 and "files 2" in out, (rc, out)

    print("include_loops_test: ok")
    return 0


if __name__ == "__main__":
    sys.exit(main())
