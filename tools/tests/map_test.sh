#!/usr/bin/env bash
# Fails when a path in docs/map.toml does not exist, a build value is not a module, or a scenario is not a scenario file.
# Paths under link/ are skipped when the link submodule is not checked out.
set -uo pipefail
root=$(cd "$(dirname "$0")/../.." && pwd)
map=$root/docs/map.toml
modules=$("$root/tools/quiet.sh" modules)

python3 -I - "$root" "$map" "$modules" <<'PY'
import os
import sys
import tomllib

root, path, mods = sys.argv[1], sys.argv[2], sys.argv[3]
modules = set(mods.split())
link_present = os.path.exists(os.path.join(root, "link", ".git"))
with open(path, "rb") as f:
    features = tomllib.load(f).get("feature", [])
bad = []
skipped = []
for feat in features:
    name = feat.get("name", "<no name>")
    for key in ("name", "module", "entry", "test", "build"):
        if key not in feat:
            bad.append(f"{name}: missing field '{key}'")
    if feat.get("build") not in modules:
        bad.append(f"{name}: build '{feat.get('build')}' is not one of {sorted(modules)}")
    for entry in feat.get("entry", []):
        if entry.startswith("link/") and not link_present:
            skipped.append(f"{name}: {entry}")
            continue
        if not os.path.exists(os.path.join(root, entry)):
            bad.append(f"{name}: missing path '{entry}'")
    if "scenario" in feat:
        scn = feat["scenario"]
        if not (isinstance(scn, str) and scn.startswith("tests/scenario/") and scn.endswith(".toml")):
            bad.append(f"{name}: scenario '{scn}' is not a tests/scenario/*.toml path")
        elif not os.path.isfile(os.path.join(root, scn)):
            bad.append(f"{name}: missing scenario '{scn}'")
for line in bad:
    print("FAIL " + line)
skip_note = f", {len(skipped)} skipped (link submodule not checked out)" if skipped else ""
print(f"map_test: {len(features)} features{skip_note}, {len(bad)} problems")
sys.exit(1 if bad else 0)
PY
