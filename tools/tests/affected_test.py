#!/usr/bin/env python3
"""Tests for tools/affected.py through its CLI."""
import json
import os
import shutil
import subprocess
import sys
import tempfile
import tomllib
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SCRIPT = ROOT / "tools" / "affected.py"
MODULES = tomllib.loads((ROOT / "docs" / "modules.toml").read_text(encoding="utf-8"))["modules"]
APPS = sorted(
    f"apps/{entry.name}"
    for entry in (ROOT / "apps").iterdir()
    if entry.is_dir() and not entry.name.startswith(".")
)


def run_cli(args, stdin=""):
    return subprocess.run(
        [sys.executable, str(SCRIPT), *args],
        input=stdin,
        capture_output=True,
        text=True,
        cwd=ROOT,
    )


def affected_files(*paths):
    proc = run_cli(["--json", "--files"], stdin="\n".join(paths) + "\n")
    assert proc.returncode == 0, (proc.returncode, proc.stderr, proc.stdout)
    data = json.loads(proc.stdout)
    assert set(data.keys()) == {"all", "reason", "modules"}, data
    assert data["modules"] == sorted(data["modules"]), data
    if data["all"]:
        assert data["reason"], data
    else:
        assert data["reason"] == "", data
    return data


def test_fallback_needs_module_inventory():
    # Use a separate checkout-shaped directory; never rename the real manifest.
    with tempfile.TemporaryDirectory() as temp:
        root = Path(temp)
        tools = root / "tools"
        tools.mkdir()
        docs = root / "docs"
        docs.mkdir()
        shutil.copyfile(SCRIPT, tools / SCRIPT.name)
        shutil.copyfile(ROOT / "tools/module-check.py", tools / "module-check.py")

        def fixture_cli():
            return subprocess.run(
                [sys.executable, str(tools / SCRIPT.name), "--json", "--files"],
                input="motion/ease.h\n",
                capture_output=True,
                text=True,
                cwd=root,
            )

        # Neither missing nor malformed metadata may report success with an empty
        # list of modules: downstream CI filters would skip the actual checks.
        for manifest in (None, "[modules\n"):
            if manifest is not None:
                (docs / "modules.toml").write_text(manifest, encoding="utf-8")
            proc = fixture_cli()
            assert proc.returncode != 0, (manifest, proc.returncode, proc.stdout)
            assert "internal error" in proc.stderr, proc.stderr

        # After inventory succeeds, failing during dependency discovery still
        # selects all known modules conservatively. The fixture has no Git repo.
        shutil.copyfile(ROOT / "docs/modules.toml", docs / "modules.toml")
        proc = fixture_cli()
        assert proc.returncode == 0, (proc.returncode, proc.stderr)
        data = json.loads(proc.stdout)
        assert data["all"] and "internal error" in data["reason"], data
        assert "motion" in data["modules"] and "shell" in data["modules"], data


def test_usage_and_plain_output():
    for bad in ([], ["a", "b", "c"], ["--nope", "HEAD"], ["--files", "HEAD"]):
        proc = run_cli(bad)
        assert proc.returncode == 2, (bad, proc.returncode, proc.stderr)

    proc = run_cli(["--files"], stdin="apps/calculator/src/main.cpp\n")
    assert proc.returncode == 0 and proc.stdout == "apps/calculator\n", (proc.returncode, proc.stdout)

    proc = run_cli(["--files"], stdin="README.md\n")
    assert proc.returncode == 0 and proc.stdout == "", (proc.returncode, proc.stdout)


def test_rule_1_git_refs_and_renames():
    same = run_cli(["--json", "HEAD", "HEAD"])
    assert same.returncode == 0, same.stderr
    assert json.loads(same.stdout) == {"all": False, "reason": "", "modules": []}, same.stdout

    missing = run_cli(["--json", "no-such-commit-xyz-000000"])
    assert missing.returncode == 0, missing.stderr
    data = json.loads(missing.stdout)
    assert data["all"] is True and data["reason"], data

    reversed_anc = run_cli(["--json", "HEAD", "HEAD~1"])
    assert reversed_anc.returncode == 0, reversed_anc.stderr
    data = json.loads(reversed_anc.stdout)
    assert data["all"] is True and "ancestor" in data["reason"], data

    both = affected_files("apps/calculator/src/a.cpp", "apps/time/src/b.cpp")
    assert both == {"all": False, "reason": "", "modules": ["apps/calculator", "apps/time"]}, both


def test_rule_2_modules_and_apps():
    assert affected_files("session/andromeda.service")["modules"] == ["session"]
    assert affected_files("apps/files/src/main.cpp")["modules"] == ["apps/files"]
    assert affected_files("apps/brandnew/src/main.cpp") == {
        "all": False,
        "reason": "",
        "modules": ["apps/brandnew"],
    }
    assert affected_files("apps/stray.txt")["all"] is True


def test_rule_3_transitive_and_real_edges():
    motion = affected_files("motion/ease.h")
    assert not motion["all"], motion
    for expected in (
        "motion",
        "andromeda-ui",
        "andromeda-services",
        "andromeda-app-kit",
        "andromeda-preview",
        "andromeda-term",
        "compositor",
        "portal",
        "shell",
        *APPS,
    ):
        assert expected in motion["modules"], (expected, motion["modules"])

    markup = affected_files("libdesk-markup/src/a.cpp")
    assert markup["modules"] == sorted(["libdesk-markup", *APPS]), markup

    calc = affected_files("apps/calculator/src/main.cpp")
    assert calc == {"all": False, "reason": "", "modules": ["apps/calculator"]}, calc

    # An edge the sources hold beyond docs/modules.toml, as tools/module-check.py reports it.
    sys.path.insert(0, str(ROOT / "tools"))
    import affected

    check = affected.load_module_check()
    held = affected.build_reverse_deps(
        check.ROOT, check, {"motion": {"deps": []}, "system": {"deps": []}}, [],
        [("system/src/main.rs", os.path.join(check.ROOT, "motion/ease.h"))],
    )
    assert affected.expand_affected(["motion"], held) == ["motion", "system"], held


def test_rule_4_all_triggers():
    triggers = [
        "LICENSE",
        "licenses/unicode.txt",
        "unknown-dir/file.txt",
        "apps/stray.txt",
        "protocol/glass_material.h",
        "tools/module-check.py",
        ".github/workflows/check-ubuntu.yml",
        "pkg/PKGBUILD",
        "debian/control",
        "justfile",
        "compositor/justfile",
        "shell/extra.just",
        "system/Cargo.toml",
        "system/Cargo.lock",
        "apps/terminal/Cargo.toml",
        "apps/terminal/Cargo.lock",
        "docs/modules.toml",
        "Dockerfile",
        "compositor/Containerfile.ci",
        "images.txt",
        "packages.list",
    ]
    for path in triggers:
        data = affected_files(path)
        assert data["all"] is True and data["reason"], (path, data)
        assert len(data["modules"]) > 0, (path, data)

    single_crate_lock = affected_files("andromeda-preview/helper/Cargo.lock")
    assert not single_crate_lock["all"], single_crate_lock
    assert "andromeda-preview" in single_crate_lock["modules"], single_crate_lock


def test_rule_5_markdown():
    for path in ("README.md", "docs/app-contracts.md", "compositor/README.md", "shell/ARCHITECTURE.md"):
        assert affected_files(path) == {"all": False, "reason": "", "modules": []}, path

    mixed = affected_files("README.md", "session/a.service")
    assert mixed == {"all": False, "reason": "", "modules": ["session"]}, mixed

    actions = affected_files("compositor/docs/user/actions.md")
    assert actions == {"all": False, "reason": "", "modules": ["compositor"]}, actions

    credits = affected_files("CREDITS.md")
    assert credits["all"] is True and credits["reason"], credits


def test_rule_6_tests_e2e():
    for path in (
        "tests/e2e/alarm.sh",
        "tests/e2e/lib.sh",
        "tests/e2e/wait.sh",
        "tests/e2e/files_picker_folders.inc",
        "tests/headless.sh",
    ):
        assert affected_files(path) == {"all": False, "reason": "", "modules": ["tests/e2e"]}, path

    for path in (
        "tests/counts.sh",
        "tests/ubuntu/apt_update.sh",
        "tests/scenario/workspace_switch.toml",
        "tests/known-failing.tsv",
        "tests/e2e/mock_nm.py",
    ):
        assert affected_files(path)["all"] is True, path


def test_rule_7_link():
    data = affected_files("link")
    assert data == {"all": False, "reason": "", "modules": ["link"]}, data


def test_every_top_level_dir_classified():
    proc = subprocess.run(
        ["git", "-C", str(ROOT), "ls-files"],
        capture_output=True,
        text=True,
        check=True,
    )
    top_dirs = sorted({line.split("/", 1)[0] for line in proc.stdout.splitlines() if "/" in line})
    for top in top_dirs:
        if top == "apps":
            for app in APPS:
                data = affected_files(f"{app}/__probe__.txt")
                assert not data["all"] and app in data["modules"], (app, data)
            continue
        data = affected_files(f"{top}/__probe__.txt")
        if data["all"]:
            continue
        expected = "tests/e2e" if top == "tests" else top
        assert expected in data["modules"], (top, data)


def test_every_modules_toml_edge():
    for dependent, info in MODULES.items():
        if info.get("meta"):
            continue
        for dep in info.get("deps", []):
            data = affected_files(f"{dep}/__probe__.txt")
            if data["all"]:
                continue
            if dependent == "apps":
                for app in APPS:
                    assert app in data["modules"], (dep, dependent, app, data)
            else:
                assert dependent in data["modules"], (dep, dependent, data)


def main():
    tests = [
        test_usage_and_plain_output,
        test_fallback_needs_module_inventory,
        test_rule_1_git_refs_and_renames,
        test_rule_2_modules_and_apps,
        test_rule_3_transitive_and_real_edges,
        test_rule_4_all_triggers,
        test_rule_5_markdown,
        test_rule_6_tests_e2e,
        test_rule_7_link,
        test_every_top_level_dir_classified,
        test_every_modules_toml_edge,
    ]
    for fn in tests:
        fn()
    print(f"affected_test: ok ({len(tests)} tests)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
