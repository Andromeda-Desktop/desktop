"""Read the app and release registry and check its projections into package metadata."""

import argparse
import configparser
import os
from pathlib import Path
import re
import shlex
import subprocess
import sys
import tomllib

ROOT = Path(__file__).resolve().parents[1]
APPS = ROOT / "apps"
FORMATS = {"arch", "deb"}
SATELLITE = "xwayland-satellite"
UNIT = r"[a-z][a-z0-9-]*"
PACKAGE = r"[a-z0-9][a-z0-9+_.-]*"
APP_ID = r"dev\.andromeda\.[A-Za-z][A-Za-z0-9]*"
LEGACY = {"executable", "documents", "components", "targets", "candidates"}
FIELDS = {"module", "id", "package_name", "platforms", "release_group", "abi_group",
          "requires_session_restart", "status", "replaced_by", "runtime"}


def require(ok, message):
    if not ok:
        raise ValueError(message)


def section(path, name):
    config = configparser.ConfigParser(interpolation=None)
    config.read_string(path.read_text())
    return config[name]


def read(path):
    try:
        return tomllib.loads(path.read_text())
    except (OSError, ValueError) as error:
        raise ValueError(f"Could not read {path}: {error}") from error


def fields(data, allowed):
    require(isinstance(data, dict), "Expected a table.")
    extra = sorted(data.keys() - allowed)
    require(not extra, f"Unknown field {', '.join(extra)}.")


def matches(value, pattern):
    return isinstance(value, str) and re.fullmatch(pattern, value) is not None


def strings(values):
    return isinstance(values, list) and all(isinstance(value, str) for value in values) and len(set(values)) == len(values)


def validate(unit, data, app, modules):
    require(matches(unit, UNIT), f"Invalid unit name {unit}.")
    fields(data, FIELDS | LEGACY if app else FIELDS - {"id"})
    module = data.get("module", "apps" if app else "")
    require(isinstance(module, str) and module in modules, f"Unknown module {module!r}.")
    if app:
        require(module == "apps", "An app belongs to the apps module.")
        require(matches(data.get("id"), APP_ID), "Expected a valid app id.")
        if data.keys() & LEGACY:
            validate_bundle(unit, data)
    names = data.get("package_name")
    fields(names, FORMATS)
    require(all(matches(name, PACKAGE) for name in names.values()), "Invalid package name.")
    platforms = data.get("platforms")
    require(strings(platforms) and platforms and set(platforms) <= {"linux", "macos-arm64"}, "Invalid platforms.")
    require(bool(names) == ("linux" in platforms), "Linux platforms require package names.")
    if "linux" in platforms and unit != SATELLITE:
        require({"arch", "deb"} <= names.keys(), "The shared Linux recipe needs Arch and Debian package names.")
    group = data.get("release_group")
    require(group in ("core", "libdesk", "models"), f"Unknown release group {group!r}.")
    require(not app or group == "libdesk", "An app must use the libdesk release group.")
    abi = data.get("abi_group")
    require(abi is None or abi == "libdesk" and group == "libdesk", f"Unknown ABI group {abi!r}.")
    require(type(data.get("requires_session_restart")) is bool, "Expected a session restart boolean.")
    status = data.get("status")
    require(status in ("active", "deprecated", "removed"), f"Unknown status {status!r}.")
    if "replaced_by" in data:
        require(status != "active" and matches(data["replaced_by"], UNIT), "Invalid replacement.")
    runtime = data.get("runtime", {})
    fields(runtime, names.keys())
    for kind, deps in runtime.items():
        pattern = f"(?:{PACKAGE}|@{UNIT})" + (r"(?:[<>=]+[a-zA-Z0-9.+_:\-]+)?" if kind == "arch" else
                             r"(?: \((?:<<|<=|=|>=|>>) (?:\$\{binary:Version\}|[a-zA-Z0-9.+_:~\-]+)\))?")
        if kind == "deb":
            pattern += r"(?: \| " + pattern + ")*"
        require(strings(deps) and all(matches(dep, pattern) or (unit == "desktop" and dep == "@apps") for dep in deps),
                f"Invalid {kind} runtime dependencies.")


def validate_bundle(unit, app):
    require(app.get("documents") == "desktop" and app.get("executable") == f"andromeda-{unit}",
            "Invalid executable or document associations.")
    require(app.get("targets") == ["linux-native"] and strings(app.get("components")), "Invalid bundle target or components.")
    candidates = app.get("candidates", {})
    fields(candidates, {"macos-arm64"})
    for target in candidates.values():
        fields(target, {"minimum", "lazy", "linked"})
        require(matches(target.get("minimum"), r"\d+\.\d+") and matches(target.get("lazy"), r"[\w.-]+\.dylib")
                and strings(target.get("linked")), "Invalid macOS bundle candidate.")


class Registry:
    def __init__(self, root):
        self.root = root
        self.units = {}
        self.apps = set()
        modules = read(root / "docs/modules.toml")["modules"]
        owners = {"id": {}, "arch": {}, "deb": {}}
        # A folder without a build file is a leftover of another branch.
        apps = {p.parent for name in ("app.toml", "meson.build") for p in (root / "apps").glob(f"[!.]*/{name}")}
        paths = [p / "app.toml" for p in sorted(apps)]
        paths += sorted((root / "packaging/units").glob("*.toml"))
        for path in paths:
            app = path.name == "app.toml" and path.parent.parent == root / "apps"
            unit = path.parent.name if app else path.stem
            try:
                require(path.is_file(), "App folder needs an app.toml.")
                require(unit not in self.units, f"Two descriptions own unit {unit}.")
                data = read(path)
                validate(unit, data, app, modules)
                identities = dict(data["package_name"])
                if app:
                    self.apps.add(unit)
                    identities["id"] = data["id"]
                for kind, name in identities.items():
                    owner = owners[kind].get(name)
                    require(owner is None, f"{name} has two owners: {owner} and {unit}.")
                    owners[kind][name] = unit
                self.units[unit] = data
            except ValueError as error:
                raise ValueError(f"{path.relative_to(root)}: {error}") from error
        for unit, data in self.units.items():
            if replacement := data.get("replaced_by"):
                require(replacement != unit and self.units.get(replacement, {}).get("status") == "active",
                        f"{unit} must name an active replacement; found {replacement}.")
            if self.shipped(unit):
                for kind, deps in data.get("runtime", {}).items():
                    for dep in deps:
                        for target in re.findall(r"@(" + UNIT + ")", dep):
                            if unit != "desktop" or target != "apps":
                                self.runtime_package(unit, target, kind)

    def shipped(self, unit):
        return self.units[unit]["status"] != "removed"

    def runtime_package(self, unit, target, kind):
        require(target in self.units and self.shipped(target) and kind in self.units[target]["package_name"],
                f"{unit} requires {target}, which has no released {kind} package.")
        return self.units[target]["package_name"][kind]

    def required(self, group, kind):
        """The units that the packages of a release group depend on, directly or through each other."""
        pending, seen = self.members(group), set()
        while pending:
            for dep in self.units[pending.pop()].get("runtime", {}).get(kind, []):
                for target in re.findall(r"@(" + UNIT + ")", dep):
                    if target in self.units and target not in seen:
                        seen.add(target)
                        pending.append(target)
        return seen

    def members(self, group):
        require(group in ("core", "libdesk", "models"), f"Unknown release group {group}.")
        return [unit for unit, data in self.units.items() if self.shipped(unit) and data["release_group"] == group]

    def tag_units(self, group):
        if group == "libdesk":
            linux = self.build_apps(group)
            other = sorted((self.apps & set(self.members(group))) - set(linux))
            return [group, *linux, *other]
        return [unit for unit in self.members(group) if unit not in ("desktop", SATELLITE)]

    def build_apps(self, group=None):
        options = (self.root / "meson_options.txt").read_text()
        choices = re.search(r"option\('parts'.*?choices:\s*\[([^\]]*)\]", options, re.S)
        require(choices, "Meson has no parts choices.")
        units = [unit for unit in re.findall(r"'([^']+)'", choices[1])
                 if unit in self.apps and self.shipped(unit) and "linux" in self.units[unit]["platforms"]]
        expected = {unit for unit in self.apps if self.shipped(unit) and "linux" in self.units[unit]["platforms"]}
        require(set(units) == expected, f"Add Meson parts choices for {', '.join(sorted(expected - set(units)))}.")
        if group == "libdesk":
            meson = (self.root / "meson.build").read_text()
            first = re.search(r"^first_app = ('[^']+')$", meson, re.M)
            early = re.search(r"^early_apps = \[([^\]]*)\]$", meson, re.M)
            require(first and early, "Meson must declare the first app and the early apps.")
            bootstrap = [unit for unit in re.findall(r"'([^']+)'", first[1] + early[1]) if unit in units]
            units = bootstrap + [unit for unit in units if unit not in bootstrap]
        return units

    def package_names(self, kind, selectors):
        result = []
        for selector in selectors:
            if selector.startswith("group:"):
                group = selector.removeprefix("group:")
                units = self.members(group)
                if group == "libdesk":
                    units = [unit for unit in units if unit not in self.apps] + self.build_apps(group)
            elif selector == "all":
                units = [unit for unit in self.units if self.shipped(unit)]
            else:
                require(selector in self.units and self.shipped(selector), f"Unknown or removed unit {selector}.")
                units = [selector]
            result.extend(self.units[unit]["package_name"][kind] for unit in units
                          if kind in self.units[unit]["package_name"])
        return result


def definition(unit):
    source = APPS / unit
    registry = Registry(ROOT)
    require(unit in registry.apps and registry.shipped(unit), f"Unknown or removed app {unit}.")
    app = registry.units[unit]
    app_id, exe = app["id"], app["executable"]
    entry = section(source / "data" / f"{app_id}.desktop", "Desktop Entry")
    documents = entry["MimeType"].rstrip(";").split(";")
    require(all(documents) and len(set(documents)) == len(documents), "missing or duplicate associations")
    require(entry["Exec"] == f"{exe} %U" and entry["Icon"] == app_id and entry.getboolean("DBusActivatable"), "desktop entry mismatch")
    return app, documents


def arch_names(path):
    result = subprocess.run(
        ["bash", "-e", "-c", 'source "$1"; printf "%s\n" "${pkgname[@]}" --; declare -F', "bash", str(path)],
        env={key: value for key, value in os.environ.items()
             if key not in {"ANDROMEDA_APP", "ANDROMEDA_CORE", "ANDROMEDA_ONLY", "srcdir", "startdir", "BASH_ENV"}},
        cwd=path.parent, text=True, capture_output=True, check=True,
    )
    lines = result.stdout.splitlines()
    boundary = lines.index("--")
    return lines[:boundary], {line.removeprefix("declare -f package_")
                              for line in lines[boundary + 1:] if line.startswith("declare -f package_")}


def inventory(label, actual, expected):
    extra, missing = actual - expected, expected - actual
    require(not extra, f"{label} defines packages absent from the registry: {', '.join(sorted(extra))}.")
    require(not missing, f"The registry has packages absent from {label}: {', '.join(sorted(missing))}.")


def runtime(registry, unit, kind, app_names=()):
    for dep in registry.units[unit].get("runtime", {}).get(kind, []):
        if dep == "@apps":
            yield from app_names
        else:
            yield re.sub(r"@(" + UNIT + ")", lambda match: registry.runtime_package(unit, match[1], kind), dep)


def registry_lines(body, deps, label):
    """Make the '# registry' lines of a depends=() array hold exactly deps; the other lines stay as written."""
    block = re.search(r"^  depends=\([^\n]*\n(?:    [^\n]*\n)*?  \)", body, re.M)
    tagged = list(re.finditer(r"^    (.*?) +# registry\n", block[0], re.M)) if block else []
    require(len(tagged) == len(re.findall(r"# registry$", body, re.M)), f"{label} has a # registry line outside depends.")
    owned = [dep for line in tagged for dep in shlex.split(line[1])]
    if sorted(owned) == sorted(deps):
        return body
    require(tagged, f"{label} needs a # registry line in a multi-line depends for: {' '.join(deps)}.")
    missing = [dep for dep in deps if dep not in owned]
    content, kept = block[0], set()
    for line in reversed(tagged):
        items = [dep for dep in shlex.split(line[1]) if dep in deps and dep not in kept]
        kept.update(items)
        lines = [items, missing] if line is tagged[-1] else [items]
        text = "".join(f"    {' '.join(map(shlex.quote, items))} # registry\n" for items in lines if items)
        content = content[:line.start()] + text + content[line.end():]
    return body[:block.start()] + content + body[block.end():]


def pkgbuild(registry, path, order):
    names = {data["package_name"]["arch"]: unit for unit, data in registry.units.items()
             if registry.shipped(unit) and data["release_group"] != "models" and "arch" in data["package_name"]}
    apps = set(registry.package_names("arch", [unit for unit in registry.apps if registry.shipped(unit)]))
    app_names = [name for name in order if name in apps]
    found = set()

    def package(match):
        name, body = match.groups()
        if name not in names:
            return match[0]
        unit = names[name]
        data = registry.units[unit]
        if name in apps:
            uses_abi = re.search(r'"[a-z-]+-abi=\$_libdesk_abi"', body)
            require(bool(uses_abi) == (data.get("abi_group") == "libdesk"),
                    f"{path.name}: {name} must match its registry ABI group.")
        deps = list(runtime(registry, unit, "arch", app_names))
        found.add(name)
        return f"package_{name}() {{\n{registry_lines(body, deps, f'{path.name}: {name}')}\n}}"

    content = re.sub(r"^package_(\S+)\(\) \{\n(.*?)\n}", package, path.read_text(), flags=re.M | re.S)
    unread = sorted(names.keys() - found)
    require(not unread, f"{path.name}: could not read the package functions of {', '.join(unread)}.")
    return content


def control(registry, path, arch_order):
    names = {data["package_name"]["deb"]: (unit, data) for unit, data in registry.units.items()
             if registry.shipped(unit) and data["release_group"] != "models"
             and "deb" in data["package_name"] and unit != SATELLITE}
    app_names = {data["package_name"].get("arch"): data["package_name"]["deb"]
                 for unit, data in registry.units.items()
                 if unit in registry.apps and registry.shipped(unit) and "deb" in data["package_name"]}
    app_order = [app_names[name] for name in arch_order if name in app_names]
    app_order += sorted(set(app_names.values()) - set(app_order))
    content = path.read_text()
    packages = re.findall(r"^Package: (\S+)$", content, re.M)
    inventory(str(path.relative_to(registry.root)), set(packages), names.keys())
    require(len(packages) == len(set(packages)), f"{path.name} defines a package twice.")

    def paragraph(match):
        name, body = match.groups()
        unit, data = names[name]
        dependencies = list(re.finditer(r"^Depends: ([^\n]*(?:\n [^\n]*)*)\n?", body, re.M))
        require(len(dependencies) <= 1, f"{path.name}: {name} defines Depends twice.")
        dep = next(iter(dependencies), None)
        clauses = [clause.strip() for clause in dep[1].split(",")] if dep else []
        expected = [clause for clause in clauses
                    if clause in ("${shlibs:Depends}", "${lazy:Depends}", "${misc:Depends}")]
        if unit in registry.apps and data.get("abi_group") == "libdesk":
            kit = registry.package_names("deb", ["kit"])[0]
            expected.append(kit + "-abi-${libdesk:Abi}")
        if data["status"] == "deprecated" and data.get("replaced_by") and unit == "libdesk":
            replacement = registry.package_names("deb", [data["replaced_by"]])[0]
            expected.append(replacement + " (= ${binary:Version})")
        expected.extend(runtime(registry, unit, "deb", app_order))
        if clauses != expected:
            lines = []
            if expected:
                line = "Depends:"
                for i, clause in enumerate(expected):
                    word = clause + ("," if i < len(expected) - 1 else "")
                    if len(line) + len(word) > 110 and line != "Depends:":
                        lines.append(line)
                        line = ""
                    line += " " + word
                lines.append(line)
            if dep:
                body = body[:dep.start()] + "".join(line + "\n" for line in lines) + body[dep.end():]
            elif lines:
                architecture = re.search(r"^Architecture: .*\n", body, re.M)
                require(architecture, f"{path.name}: {name} needs an Architecture field.")
                body = body[:architecture.end()] + "\n".join(lines) + "\n" + body[architecture.end():]
        return f"Package: {name}\n{body}"

    return re.sub(r"^Package: (\S+)\n(.*?)(?=\n\n|\Z)", paragraph, content, flags=re.M | re.S)


def check(registry, update=False):
    root = registry.root
    arch = root / "pkg/PKGBUILD"
    order, functions = arch_names(arch)
    main = set(registry.package_names("arch", ["group:core", "group:libdesk"]))
    inventory("pkg/PKGBUILD", set(order), main)
    inventory("package functions in pkg/PKGBUILD", functions, main)
    require(len(order) == len(main), "pkg/PKGBUILD defines a package twice.")
    satellite = (root / "tools/deb-xwayland-satellite.sh").is_file()
    require(satellite == (SATELLITE in registry.units and registry.shipped(SATELLITE)),
            "The xwayland-satellite package needs both a registry description and its Debian packaging script.")
    models = set(registry.members("models"))
    for model in sorted((root / "pkg").glob("*/PKGBUILD")):
        require(model.parent.name in models or model.parent.name == "wallpapers",
                f"{model.relative_to(root)} defines a package absent from the registry.")
    for unit in models:
        model = root / "pkg" / unit / "PKGBUILD"
        require(model.is_file(), f"The registry has {unit}, but {model.relative_to(root)} is missing.")
        names, _ = arch_names(model)
        inventory(str(model.relative_to(root)), set(names), set(registry.package_names("arch", [unit])))
        require(registry.package_names("deb", [unit]) == names, f"{unit}: model deb names come from the model PKGBUILD.")
    meson = (root / "meson.build").read_text()
    unbuilt = [unit for unit in registry.build_apps() if f"'{unit}'" not in meson]
    require(not unbuilt, f"meson.build never configures {', '.join(unbuilt)}.")
    projections = {
        arch: pkgbuild(registry, arch, order),
        root / "debian/control": control(registry, root / "debian/control", order),
    }
    workflow = root / ".github/workflows/release-apps.yml"
    if workflow.is_file():
        tags = ", ".join(f'"{unit}-v*"' for unit in registry.tag_units("libdesk"))
        content, count = re.subn(r"^    tags: .* # registry$", f"    tags: [{tags}] # registry", workflow.read_text(), flags=re.M)
        require(count == 1, "release-apps.yml needs one registry tag filter.")
        projections[workflow] = content
    for path, content in projections.items():
        if path.read_text() == content:
            continue
        require(update, f"{path.relative_to(root)} differs from the registry. Run just registry-sync.")
        path.write_text(content)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--root", type=Path, default=os.environ.get("ANDROMEDA_REGISTRY_ROOT", ROOT))
    commands = parser.add_subparsers(dest="command", required=True)
    for command in ("check", "sync", "model-units"):
        commands.add_parser(command)
    commands.add_parser("apps").add_argument("platform", choices=["linux", "macos-arm64"], nargs="?", default="linux")
    commands.add_parser("build-apps").add_argument("group", choices=["libdesk"], nargs="?")
    for command in ("group", "tag-units", "platforms", "abi"):
        commands.add_parser(command).add_argument("unit")
    for command in ("packages", "tag-packages"):
        packages = commands.add_parser(command)
        packages.add_argument("format", choices=sorted(FORMATS))
        packages.add_argument("selectors", nargs="+")
    commands.choices["packages"].add_argument("--group", choices=["core", "libdesk"])
    dependencies = commands.add_parser("runtime")
    dependencies.add_argument("format", choices=sorted(FORMATS))
    dependencies.add_argument("unit")
    commands.add_parser("separate-apps").add_argument("format", choices=sorted(FORMATS))
    pairs = commands.add_parser("pairs")
    pairs.add_argument("packages", nargs="+")
    args = parser.parse_args()
    command = args.command
    try:
        registry = Registry(args.root.resolve())
        if command in ("check", "sync"):
            check(registry, update=command == "sync")
            print("registry-check: package definitions agree with the registry.")
        elif command == "packages":
            if args.group:
                invalid = set(args.selectors) - set(registry.tag_units(args.group))
                require(not invalid, f"Unknown or removed {args.group} release units: {', '.join(sorted(invalid))}.")
            print(*registry.package_names(args.format, args.selectors))
        elif command == "runtime":
            registry.package_names(args.format, [args.unit])
            apps = [unit for unit in sorted(registry.apps) if registry.shipped(unit)]
            app_names = registry.package_names(args.format, apps)
            print((", " if args.format == "deb" else " ").join(runtime(registry, args.unit, args.format, app_names)))
        elif command == "tag-packages":
            units = []
            for unit in args.selectors:
                if unit == "libdesk":
                    if registry.shipped(unit):
                        units.append(unit)
                    units.append(registry.units[unit]["replaced_by"])
                else:
                    units.append(unit)
            print(*registry.package_names(args.format, units))
        elif command == "pairs":
            packages = {data["package_name"].get("arch"): data["package_name"].get("deb")
                        for unit, data in registry.units.items() if registry.shipped(unit)}
            for name in args.packages:
                require(packages.get(name), f"No Debian package is registered for {name}.")
                print(name, packages[name])
        elif command == "separate-apps":
            needed = registry.required("core", args.format)
            apps = [unit for unit in sorted(registry.apps) if registry.shipped(unit) and unit not in needed]
            print(*registry.package_names(args.format, apps))
        elif command == "apps":
            print(*sorted(unit for unit in registry.apps
                          if registry.shipped(unit) and args.platform in registry.units[unit]["platforms"]))
        elif command == "build-apps":
            print(*registry.build_apps(args.group))
        elif command == "model-units":
            # The picture-text models are built before the depth model.
            print(*sorted(registry.members("models"), reverse=True))
        elif command == "tag-units":
            print(*registry.tag_units(args.unit))
        else:
            unit = args.unit
            if command == "group" and unit in ("core", "libdesk"):
                print(unit)
                return
            require(unit in registry.units and registry.shipped(unit), f"Unknown or removed unit {unit}.")
            data = registry.units[unit]
            if command == "group":
                print(data["release_group"])
            elif command == "platforms":
                print(*data["platforms"])
            else:
                print(data.get("abi_group", ""))
    except (OSError, ValueError, subprocess.CalledProcessError) as error:
        print(f"registry: {error}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
