#!/usr/bin/env python3
"""tools/build-why.py on a small project, with the ninja that is installed."""
import pathlib
import subprocess
import tempfile
import time
import unittest

TOOL = pathlib.Path(__file__).resolve().parents[1] / "build-why.py"
RULES = """rule copy
  command = cat $in > $out {extra}
build a.o: copy a.txt | shared.h
build b.o: copy b.txt | shared.h
build all.out: copy a.o b.o
"""


class BuildWhy(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.dir = pathlib.Path(folder.name)
        for name in ("a.txt", "b.txt", "shared.h"):
            (self.dir / name).write_text(name)
        self.rules("")
        subprocess.run(["ninja", "-C", self.dir], check=True, stdout=subprocess.DEVNULL)
        time.sleep(0.02)

    def rules(self, extra):
        (self.dir / "build.ninja").write_text(RULES.format(extra=extra))

    def ask(self, *targets):
        return subprocess.run([TOOL, self.dir, *targets], check=True, text=True, capture_output=True).stdout

    def test_nothing(self):
        self.assertEqual(self.ask(), "nothing to build\n")

    def test_one_file_that_two_steps_read(self):
        (self.dir / "shared.h").write_text("new")
        said = self.ask()
        self.assertIn("3 steps to run", said)
        self.assertRegex(said, r"(?m)^ +2  changed: \S*/shared\.h$")

    def test_only_the_asked_target(self):
        (self.dir / "shared.h").write_text("new")
        self.assertRegex(self.ask("a.o"), r"(?m)^ +1  changed: \S*/shared\.h$")

    def test_other_command(self):
        self.rules("; true")
        self.assertRegex(self.ask(), r"(?m)^ +\d  other compiler or linker command$")

    def test_missing_output(self):
        (self.dir / "b.o").unlink()
        said = self.ask()
        self.assertIn("2 steps to run", said)
        self.assertRegex(said, r"(?m)^ +1  output missing\n +such as b\.o$")

    def test_a_step_that_always_runs(self):
        with open(self.dir / "build.ninja", "a") as rules:
            rules.write("build PHONY: phony\nbuild version.h: copy a.txt | PHONY\n")
        self.assertRegex(self.ask("version.h"), r"(?m)^ +1  runs at every build")

    def test_it_builds_nothing(self):
        (self.dir / "a.txt").write_text("new")
        self.ask()
        self.assertEqual((self.dir / "a.o").read_text(), "a.txt")
        self.assertIn("a.txt", self.ask())


if __name__ == "__main__":
    unittest.main()
