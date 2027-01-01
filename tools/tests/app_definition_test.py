from pathlib import Path
import subprocess
import sys
import tempfile
import unittest


READER = Path(__file__).resolve().parents[1] / "app_definition.py"
APP = """id = "dev.andromeda.Sample"
platforms = ["linux"]
release_group = "libdesk"
requires_session_restart = false
status = "active"

[package_name]
arch = "sample-bin"
deb = "sample"

[runtime]
arch = ["runtime-tool"]
deb = ["runtime-tool"]
"""
ARCH = """pkgname=(sample-bin)
package_sample-bin() {
  depends=(
    first-library
    runtime-tool # registry
    last-library
  )
}
"""
CONTROL = """Source: fixture

Package: sample
Architecture: all
Depends: ${misc:Depends}, runtime-tool
Description: fixture
"""


class RegistryTest(unittest.TestCase):
    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.root = Path(directory.name)
        self.write("docs/modules.toml", "[modules]\napps = {}\n")
        self.write("apps/sample/app.toml", APP)
        self.write("meson.build", "first_app = 'sample'\nearly_apps = []\n")
        self.write("meson_options.txt", "option('parts', type: 'array', choices: ['sample'])\n")
        self.write("pkg/PKGBUILD", ARCH)
        self.write("debian/control", CONTROL)

    def write(self, path, content):
        path = self.root / path
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(content)

    def call(self, *args):
        return subprocess.run([sys.executable, str(READER), "--root", str(self.root), *args],
                              capture_output=True, text=True)

    def ok(self, *args):
        result = self.call(*args)
        self.assertEqual(result.returncode, 0, result.stderr)
        return result.stdout.strip()

    def fails(self, message, *args):
        result = self.call(*args)
        self.assertEqual(result.returncode, 1, result)
        self.assertIn(message, result.stderr)

    def test_app_directory_requires_a_description(self):
        self.ok("check")
        self.write("apps/extra/build/leftover", "")
        self.ok("check")
        self.write("apps/extra/meson.build", "")
        self.fails("apps/extra/app.toml: App folder needs an app.toml.", "check")

    def test_runtime_dependency_drift(self):
        self.write("pkg/PKGBUILD", ARCH.replace("runtime-tool", "other-tool"))
        self.fails("pkg/PKGBUILD differs from the registry.", "check")
        self.ok("sync")
        # The link dependencies and their places stay.
        self.assertEqual((self.root / "pkg/PKGBUILD").read_text(), ARCH)
        self.write("debian/control", CONTROL.replace("runtime-tool", "other-tool"))
        self.fails("debian/control differs from the registry.", "check")
        self.ok("sync")
        self.ok("check")

    def test_removed_app_is_not_selected_and_cannot_still_be_packaged(self):
        self.assertEqual(self.ok("packages", "deb", "group:libdesk"), "sample")
        self.write("apps/sample/app.toml", APP.replace('"active"', '"removed"'))
        self.assertEqual(self.ok("apps"), "")
        self.assertEqual(self.ok("packages", "arch", "group:libdesk"), "")
        self.fails("packages absent from the registry: sample-bin.", "check")
        self.write("pkg/PKGBUILD", "pkgname=()\n")
        self.write("debian/control", "Source: fixture\n")
        self.ok("check")

    def test_app_that_a_core_package_needs_is_not_separate(self):
        self.write("docs/modules.toml", "[modules]\napps = {}\nshell = {}\n")
        self.write("apps/other/app.toml", APP.replace("Sample", "Other").replace('"sample-bin"', '"other-bin"')
                   .replace('"sample"', '"other"'))
        self.write("meson_options.txt", "option('parts', type: 'array', choices: ['sample', 'other'])\n")
        self.write("packaging/units/shell.toml", 'module = "shell"\nplatforms = ["linux"]\nrelease_group = "core"\n'
                   'requires_session_restart = true\nstatus = "active"\n\n[package_name]\narch = "shell-bin"\n'
                   'deb = "shell"\n\n[runtime]\ndeb = ["@sample"]\n')
        self.assertEqual(self.ok("separate-apps", "deb"), "other")

    def test_app_must_be_part_of_the_build(self):
        self.write("meson.build", "first_app = 'files'\nearly_apps = []\n")
        self.fails("meson.build never configures sample.", "check")

    def test_package_must_have_a_definition(self):
        self.write("debian/control", "Source: fixture\n")
        self.fails("packages absent from debian/control: sample.", "check")

    def test_invalid_descriptions(self):
        for change, expected in (
            ('deps = []\n', "Unknown field deps."),
            ('module = "absent"\n', "Unknown module 'absent'."),
            (APP.replace('"active"', '"gone"'), "Unknown status 'gone'."),
        ):
            with self.subTest(expected=expected):
                self.write("apps/sample/app.toml", change if change.startswith("id") else change + APP)
                self.fails(expected, "check")
        self.write("apps/sample/app.toml", APP)
        self.write("apps/second/app.toml", APP.replace('"sample-bin"', '"other-bin"').replace('"sample"', '"other"'))
        self.fails("dev.andromeda.Sample has two owners", "check")


if __name__ == "__main__":
    unittest.main()
