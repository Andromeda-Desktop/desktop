#!/usr/bin/env bash
set -euo pipefail
tools=$(cd "$(dirname "$0")/.." && pwd)
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
export GIT_AUTHOR_NAME=t GIT_AUTHOR_EMAIL=t@example.invalid GIT_COMMITTER_NAME=t GIT_COMMITTER_EMAIL=t@example.invalid
export FIXTURE=$work PATH=$work/bin:$PATH GITHUB_REPOSITORY=test/desktop RELEASE_GPG_KEY=test
mkdir -p "$work/bin" "$work/repo/tools" "$work/releases/"{repo,debian} "$work/locks" "$work/runs"
touch "$work/releases/"{repo,debian}/Packages
cp "$tools/"{app-release-version,collect-artifacts,publish-lock,release-assets,release-coordinated,release-notes,release-publish,repo-publish}.sh \
  "$tools/"{app_definition,repo-check}.py "$work/repo/tools/"

cat > "$work/bin/gh" <<'GH'
#!/usr/bin/env python3
import hashlib
import json
import os
import shutil
import signal
import sys
from pathlib import Path

root = Path(os.environ["FIXTURE"])
cut = os.environ.get("CUT")
args = sys.argv[1:]


def opt(flag, default=None):
    return args[args.index(flag) + 1] if flag in args else default


def record(message):
    with (root / "events").open("a") as events:
        events.write(message + "\n")


def emit(value):
    print(json.dumps(value))


if args[:2] == ["run", "view"]:
    print("completed")
elif args[:2] == ["run", "rerun"]:
    record("rerun " + args[2])
elif args[:2] == ["run", "download"]:
    names = [args[i + 1] for i, arg in enumerate(args) if arg == "-n"]
    for name in names:
        dest = Path(opt("-D"))
        shutil.copytree(root / "runs" / args[2] / name, dest / name if len(names) > 1 else dest, dirs_exist_ok=True)
elif args[0] == "release":
    action, tag = args[1:3]
    release = root / "releases" / tag
    if action == "view":
        sys.exit(0 if release.is_dir() else 1)
    if action == "create":
        release.mkdir()
        record("created " + tag)
    elif action == "download":
        got = False
        for name in [args[i + 1] for i, arg in enumerate(args) if arg == "-p"]:
            if (release / name).is_file():
                if opt("-O"):
                    shutil.copyfile(release / name, opt("-O"))
                else:
                    dest = Path(opt("-D"))
                    dest.mkdir(exist_ok=True)
                    shutil.copyfile(release / name, dest / name)
                got = True
        sys.exit(0 if got else 1)
    elif action == "upload":
        for arg in args[5:]:
            if arg.startswith("--"):
                continue
            file = Path(arg)
            dest = release / file.name
            if cut == "fact" and file.name == "index-apt.gpg":
                sys.exit(1)
            with dest.open("wb" if "--clobber" in args else "xb") as out:
                out.write(file.read_bytes())
            record(f"uploaded {tag}/{file.name}")
        if cut == "tag" and tag.startswith("v") and any(arg.endswith(".deb") for arg in args):
            os.kill(os.getppid(), signal.SIGTERM)
            sys.exit(1)
    else:
        sys.exit(f"unexpected release command: {args}")
elif args[0] == "api":
    endpoint = next(arg for arg in args if arg.startswith("repos/"))
    path = endpoint.removeprefix("repos/test/desktop/")
    fields = dict(arg.split("=", 1) for i, arg in enumerate(args) if i and args[i - 1] in ("-f", "-F"))
    if path.startswith("git/trees") or path == "git/commits":
        print(os.getpid())
    elif path == "git/refs":
        try:
            with (root / fields["ref"].removeprefix("refs/")).open("x") as lock:
                lock.write(fields["sha"])
        except FileExistsError:
            sys.exit(1)
    elif path.startswith("git/ref/"):
        print((root / path.removeprefix("git/ref/")).read_text())
    elif path.startswith("git/commits/"):
        print("2100-01-01T00:00:00Z")
    elif path.startswith("git/refs/"):
        (root / path.removeprefix("git/refs/")).unlink()
    elif path.startswith("releases/tags/"):
        tag = path.rsplit("/", 1)[1]
        print(tag)
    elif path.endswith("assets?per_page=100"):
        tag = path.split("/")[1]
        files = list((root / "releases" / tag).iterdir())
        query = opt("-q")
        if query and "size" in query:
            for file in files:
                print(f"./{file.name} {file.stat().st_size}")
        elif query:
            for file in files:
                print(file.name, file.name)
        else:
            emit([[{"name": file.name, "id": file.name, "digest": "sha256:" + hashlib.sha256(file.read_bytes()).hexdigest()}
                   for file in files]])
    elif path.endswith("/dispatches"):
        record("mac " + fields["inputs[version]"])
        with open(root / "mac-runs", "a") as runs:
            runs.write(f"release-mac {fields['inputs[version]']} {fields['inputs[ref]']}\n")
    elif "release-mac.yml/runs" in path:
        runs = root / "mac-runs"
        titles = runs.read_text().splitlines() if runs.exists() else []
        emit([{"workflow_runs": [{"id": 34 + i, "display_title": title} for i, title in enumerate(titles)]}])
    else:
        sys.exit(f"unexpected API command: {args}")
else:
    sys.exit(f"unexpected command: {args}")
GH

cat > "$work/bin/gpg" <<'GPG'
#!/usr/bin/env bash
set -euo pipefail
case " $* " in
  *' --import '*) exit 0 ;;
  *' --list-secret-keys '*|*' --show-keys '*) echo 'fpr:::::::::test:'; exit 0 ;;
esac
out=
while (($#)); do
  case $1 in
    --status-fd) echo '[GNUPG:] VALIDSIG test' >&"$2"; shift ;;
    -o|--output) out=$2; shift ;;
  esac
  [[ $# != 1 || -z $out ]] || { if [[ $out == "$1" ]]; then cat > "$out"; else cp "$1" "$out"; fi; }
  shift
done
GPG
cat > "$work/bin/dpkg-scanpackages" <<'DPKG'
#!/usr/bin/env bash
set -euo pipefail
for package in ./*.deb; do
  cat "$package"
  echo "Filename: $package"
  echo "Size: $(stat -c %s "$package")"
  echo
done
DPKG
cat > "$work/bin/apt-ftparchive" <<'APT'
#!/usr/bin/env bash
set -euo pipefail
sum=$(sha256sum < Packages)
printf 'SHA256:\n %s %s Packages\n' "${sum%% *}" "$(stat -c %s Packages)"
APT
printf '#!/usr/bin/env bash\nexit 0\n' > "$work/bin/sleep"
chmod +x "$work/bin/"*

cd "$work/repo"
mkdir -p apps/editor docs packaging/units
printf '[modules]\napps = {}\n' > docs/modules.toml
printf "first_app = 'editor'\nearly_apps = []\n" > meson.build
printf "option('parts', choices: ['editor'])\n" > meson_options.txt
cat > apps/editor/app.toml <<'TOML'
id = "dev.andromeda.Example"
platforms = ["linux"]
release_group = "libdesk"
requires_session_restart = false
status = "active"
[package_name]
arch = "example-editor"
deb = "example-editor"
TOML
cat > packaging/units/kit.toml <<'TOML'
module = "apps"
platforms = ["linux"]
release_group = "libdesk"
requires_session_restart = true
status = "active"
[package_name]
arch = "example-kit"
deb = "example-kit"
TOML
cat > packaging/units/libdesk.toml <<'TOML'
module = "apps"
platforms = ["linux"]
release_group = "libdesk"
requires_session_restart = false
status = "deprecated"
replaced_by = "kit"
[package_name]
arch = "example-libdesk"
deb = "example-libdesk"
TOML
git init -q -b main
git init -q --bare "$work/origin"
git remote add origin "$work/origin"
echo fixture > andromeda-release.asc
echo fixture > install.sh
run_for() {
  local id=$1 version=$2 sha system base dir
  echo "$id" > code
  git add . && git commit -qm "$id"
  git push -q origin main
  sha=$(git rev-parse HEAD)
  mkdir -p "$work/runs/$id/release-plan-1"
  printf 'sha=%s\ncore=%s\nlibdesk=%s\n' "$sha" "$version" "$version" > "$work/runs/$id/release-plan-1/release-plan.env"
  for system in ubuntu debian; do
    base=26.04
    [[ $system == ubuntu ]] || base=testing
    dir=$work/runs/$id
    mkdir -p "$dir/"{apt,deb,symbols-core,symbols-apps}-"$base"-1 "$dir/tested-$id-$system"
    printf 'Package: andromeda\nVersion: %s\nArchitecture: all\nDescription: %s\n' "$version" "$base" > "$dir/apt-$base-1/andromeda_${version}_all.deb"
    printf 'Package: andromeda-libdesk\nVersion: %s\nArchitecture: all\nDescription: %s\n' "$version" "$base" > "$dir/deb-$base-1/andromeda-libdesk_${version}_all.deb"
    echo "$base" > "$dir/symbols-apps-$base-1/apps-$base.tar"
    echo "$base" > "$dir/symbols-core-$base-1/core-$base.tar"
    jq -n --arg base "$base" '
      {plan: "release-plan-1", apps: ("deb-" + $base + "-1"), core: ("apt-" + $base + "-1"),
       app_symbols: ("symbols-apps-" + $base + "-1"), core_symbols: ("symbols-core-" + $base + "-1")}' > "$dir/tested-$id-$system/tested.json"
  done
  echo "$sha"
}
one=$(run_for 1 2026.1.1)
two=$(run_for 2 2026.1.2)
three=$(run_for 3 2026.1.3)
publish() (
  local system=$1 sha=$2 id=$3
  cd "$(mktemp -d "$work/publish.XXXXXX")"
  git clone -q "$work/origin" -b main checkout
  cd checkout
  bash tools/release-coordinated.sh "$system" "$sha" "$id" "$id-$system"
)
current() (
  cd "$(mktemp -d "$work/status.XXXXXX")"
  git clone -q "$work/origin" -b main checkout
  cd checkout
  tools/repo-publish.sh apt "$1" --status
)

if CUT=tag publish ubuntu "$one" 1; then exit 1; fi
[[ "$(grep -c '^mac ' "$work/events")" == 1 && ! -s $work/releases/repo/Packages ]]
publish ubuntu "$one" 1
publish debian "$one" 1
cmp "$work/runs/1/apt-26.04-1/andromeda_2026.1.1_all.deb" "$work/releases/v2026.1.1/andromeda_2026.1.1_all.deb"
cmp "$work/runs/1/apt-testing-1/andromeda_2026.1.1_all.deb" "$work/releases/debian/andromeda_2026.1.1_all.deb"
[[ $(grep -c '^mac ' "$work/events") == 1 ]]
echo 'pass a crash after tags and a late distro keep the Ubuntu tag bytes and dispatch macOS once'

if CUT=fact publish ubuntu "$two" 2; then exit 1; fi
[[ $(current repo) == "$two 2026.1.2 2026.1.2"$'\n'recover ]]
cp "$work/releases/repo/Packages" "$work/packages-before-repair"
uploads=$(grep -c '^uploaded repo/Packages$' "$work/events")
publish ubuntu "$two" 2
cmp "$work/packages-before-repair" "$work/releases/repo/Packages"
[[ $(grep -c '^uploaded repo/Packages$' "$work/events") == "$uploads" ]]
[[ $(current repo) == "$two 2026.1.2 2026.1.2" ]]
echo 'pass a crash before the fact is recovered from the signed index without uploading it again'

publish debian "$three" 3 & first=$!
publish debian "$three" 3 & second=$!
wait "$first"
wait "$second"
[[ $(current debian) == "$three 2026.1.3 2026.1.3" && $(grep -c '^mac 2026.1.3$' "$work/events") == 1 ]]
[[ $(grep -c '^uploaded debian/andromeda_2026.1.3_all.deb$' "$work/events") == 1 ]]
cp "$work/events" "$work/events-before-stale"
publish debian "$two" 2
publish debian "$three" 3
cmp "$work/events" "$work/events-before-stale"
echo 'pass simultaneous writers, a skipped version, duplicate retries, and a stale writer'

four=$(run_for 4 2026.1.4)
git push -q origin "$one:refs/tags/editor-v2026.1.4"
if publish ubuntu "$four" 4 > "$work/conflict" 2>&1; then exit 1; fi
grep -q 'editor-v2026.1.4 points to' "$work/conflict"
grep -qx 'rerun 4' "$work/events"
[[ $(current repo) == "$two 2026.1.2 2026.1.2" ]]
echo 'pass a tag collision blocks the index with the conflicting tag named'

mkdir "$work/standalone"
printf 'Package: andromeda-terminal\nVersion: 2026.1.9\nArchitecture: all\n' > "$work/standalone/andromeda-terminal_2026.1.9_all.deb"
tools/repo-publish.sh apt repo "$work/standalone"
[[ $(current repo) == "$two 2026.1.2 2026.1.2" ]]
echo 'pass a standalone app preserves the coordinated fact'

echo different > "$work/standalone/andromeda_2026.1.1_all.deb"
if KEEP_RELEASE_ASSETS=true tools/release-publish.sh v2026.1.1 - 2026.1.1 "$work/standalone/andromeda_2026.1.1_all.deb" \
  > "$work/conflict" 2>&1; then
  exit 1
fi
grep -q 'exists with different bytes' "$work/conflict"
cmp "$work/runs/1/apt-26.04-1/andromeda_2026.1.1_all.deb" "$work/releases/v2026.1.1/andromeda_2026.1.1_all.deb"
echo 'pass a same-name asset with different bytes is rejected'
