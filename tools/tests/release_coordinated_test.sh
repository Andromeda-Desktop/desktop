#!/usr/bin/env bash
set -euo pipefail
tools=$(cd "$(dirname "$0")/.." && pwd)
work=$(mktemp -d)
trap 'gpgconf --kill all; gpgconf --homedir "$work/theirs" --kill all; rm -rf "$work"' EXIT
export GIT_AUTHOR_NAME=t GIT_AUTHOR_EMAIL=t@example.invalid GIT_COMMITTER_NAME=t GIT_COMMITTER_EMAIL=t@example.invalid
export FIXTURE=$work PATH=$work/bin:$PATH GITHUB_REPOSITORY=test/desktop GNUPGHOME=$work/gnupg
mkdir -p "$work/bin" "$work/repo/tools" "$work/releases/"{repo,debian} "$work/locks" "$work/runs"
mkdir -m 700 "$GNUPGHOME"
touch "$work/releases/"{repo,debian}/Packages
cp "$tools/"{app-release-version,collect-artifacts,freeze-stable,publish-lock,release-assets,release-coordinated,release-notes,release-publish,repo-publish,repo-stable,stable-e2e}.sh \
  "$tools/"{app_definition,repo-check}.py "$work/repo/tools/"

cat > "$work/bin/gh" <<'GH'
#!/usr/bin/env python3
import fnmatch
import hashlib
import json
import os
import shutil
import signal
import subprocess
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
        if tag.startswith("stable"):
            assert "--latest=false" in args
        release.mkdir()
        record("created " + tag)
    elif action == "download":
        got = False
        patterns = [args[i + 1] for i, arg in enumerate(args) if arg == "-p"]
        held = os.listdir(release) if release.is_dir() else []
        for name in [name for pattern in patterns for name in fnmatch.filter(held, pattern)]:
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
        # Another publisher runs to its end while this one uploads the tested set.
        if cut == "overtake" and any(fnmatch.fnmatch(Path(arg).name, "set-*.deb") for arg in args[5:]):
            others = {key: value for key, value in os.environ.items() if key != "CUT"}
            subprocess.run(["bash", "-c", os.environ["OVERTAKE"]], env=others, check=True)
        for arg in args[5:]:
            if arg.startswith("--"):
                continue
            file = Path(arg)
            dest = release / file.name
            if cut == "fact" and file.name == "index-apt.gpg":
                sys.exit(1)
            if cut == "early" and file.name == "Packages":
                sys.exit(1)
            if cut == "record" and fnmatch.fnmatch(file.name, "set-*.gpg"):
                sys.exit(1)
            if tag.startswith("stable"):
                if cut == "stable-before-index" and file.name.startswith("index-"):
                    sys.exit(1)
                if cut == "stable-clients" and file.name == "Release":
                    sys.exit(1)
                if cut == "hold" and file.name.startswith("index-"):
                    (root / "first-ready").write_text("ready\n")
                    (root / "first-go").read_text()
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
        if not (root / "releases" / tag).is_dir():
            sys.exit("release not found (HTTP 404)")
        print(tag)
    elif path.startswith("releases/assets/"):
        tag, file = path.split("/", 2)[2].split("~", 1)
        (root / "releases" / tag / file).unlink()
    elif path.endswith("assets?per_page=100"):
        tag = path.split("/")[1]
        files = list((root / "releases" / tag).iterdir())
        query = opt("-q")
        if query and "size" in query:
            for file in files:
                print(f"./{file.name} {file.stat().st_size}")
        elif query and "select(.state" in query:
            for file in files:
                print(file.name)
        elif query:
            for file in files:
                print(tag + "~" + file.name, file.name)
        else:
            emit([[{"name": file.name, "id": tag + "~" + file.name, "digest": "sha256:" + hashlib.sha256(file.read_bytes()).hexdigest()}
                   for file in files]])
    elif path.startswith("actions/artifacts?name="):
        name = path.split("=", 1)[1].split("&", 1)[0]
        for run in (root / "runs").iterdir():
            if (run / name).is_dir():
                print(run.name)
    elif path.startswith("actions/runs/"):
        print((root / "runs" / path.rsplit("/", 1)[1] / "run.json").read_text())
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

cat > "$work/bin/dpkg-scanpackages" <<'DPKG'
#!/usr/bin/env bash
set -euo pipefail
for package in ./*.deb; do
  cat "$package"
  echo "Filename: $package"
  echo "Size: $(stat -c %s "$package")"
  sum=$(sha256sum < "$package")
  echo "SHA256: ${sum%% *}"
  echo
done
DPKG
cat > "$work/bin/apt-ftparchive" <<'APT'
#!/usr/bin/env bash
set -euo pipefail
sum=$(sha256sum < Packages)
printf 'SHA256:\n %s %s Packages\n' "${sum%% *}" "$(stat -c %s Packages)"
APT
cat > "$work/bin/sleep" <<'SH'
#!/usr/bin/env bash
if [[ $1 == 15 && ${WAIT_LOCK:-} == yes ]]; then
  echo waiting > "$FIXTURE/second-ready"
  read -r _ < "$FIXTURE/second-go"
fi
SH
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
gpg --batch --passphrase '' --quick-gen-key release ed25519 sign
gpg --batch --armor --export release > andromeda-release.asc
export RELEASE_GPG_KEY
RELEASE_GPG_KEY=$(gpg --batch --armor --export-secret-keys release)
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
    if [[ -n ${EDITOR_VERSION:-} ]]; then
      printf 'Package: andromeda-editor\nVersion: %s\nArchitecture: all\nDescription: %s\n' \
        "$EDITOR_VERSION" "$base" > "$dir/deb-$base-1/andromeda-editor_${EDITOR_VERSION}_all.deb"
    fi
    if [[ ${DEBUG_SYSTEM:-} == "$system" ]]; then
      printf 'Package: andromeda-dbgsym\nVersion: %s\nArchitecture: all\nDepends: andromeda (= 0)\n' \
        "$version" > "$dir/apt-$base-1/andromeda-dbgsym_${version}_all.deb"
    fi
    echo "$base" > "$dir/symbols-apps-$base-1/apps-$base.tar"
    echo "$base" > "$dir/symbols-core-$base-1/core-$base.tar"
    tools/collect-artifacts.sh "$dir/$system" "$dir/"{apt,deb}-"$base"-1/*.deb
    tools/repo-check.py apt "$dir/$system" --local-assets > "$dir/$system/files.json"
    jq -n --arg base "$base" --slurpfile files "$dir/$system/files.json" '
      {plan: "release-plan-1", apps: ("deb-" + $base + "-1"), core: ("apt-" + $base + "-1"),
       app_symbols: ("symbols-apps-" + $base + "-1"), core_symbols: ("symbols-core-" + $base + "-1"),
       packages: $files[0]}' > "$dir/tested-$id-$system/tested.json"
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
export -f publish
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

record_of() { gpg --batch --decrypt "$work/releases/v$2/set-$1.gpg" 2> /dev/null; }

if CUT=early publish ubuntu "$two" 2; then exit 1; fi
cmp "$work/runs/2/apt-26.04-1/andromeda_2026.1.2_all.deb" "$work/releases/v2026.1.2/set-ubuntu-andromeda_2026.1.2_all.deb"
cmp "$work/runs/2/deb-26.04-1/andromeda-libdesk_2026.1.2_all.deb" \
  "$work/releases/v2026.1.2/set-ubuntu-andromeda-libdesk_2026.1.2_all.deb"
[[ ! -e $work/releases/v2026.1.2/set-ubuntu.gpg && $(current repo) == "$one 2026.1.1 2026.1.1" ]]
echo 'pass the tested set is kept before Early lists it, and a failed publication signs no record'

if CUT=fact publish ubuntu "$two" 2; then exit 1; fi
[[ $(current repo) == "$two 2026.1.2 2026.1.2"$'\n'recover && ! -e $work/releases/v2026.1.2/set-ubuntu.gpg ]]
cp "$work/releases/repo/Packages" "$work/packages-before-repair"
uploads=$(grep -c '^uploaded repo/Packages$' "$work/events")
publish ubuntu "$two" 2
cmp "$work/packages-before-repair" "$work/releases/repo/Packages"
[[ $(grep -c '^uploaded repo/Packages$' "$work/events") == "$uploads" ]]
[[ $(current repo) == "$two 2026.1.2 2026.1.2" ]]
[[ $(record_of ubuntu 2026.1.2 | head -n1) == "$two 2026.1.2 2026.1.2" ]]
echo 'pass a crash before the fact is recovered from the signed index without uploading it again'

if CUT=record publish debian "$two" 2; then exit 1; fi
[[ $(current debian) == "$two 2026.1.2 2026.1.2"$'\n'recover && ! -e $work/releases/v2026.1.2/set-debian.gpg ]]
rm "$work/releases/v2026.1.2/set-debian-andromeda_2026.1.2_all.deb"
uploads=$(grep -c '^uploaded debian/Packages$' "$work/events")
publish debian "$two" 2
cmp "$work/runs/2/apt-testing-1/andromeda_2026.1.2_all.deb" "$work/releases/v2026.1.2/set-debian-andromeda_2026.1.2_all.deb"
[[ $(grep -c '^uploaded debian/Packages$' "$work/events") == "$uploads" ]]
[[ $(current debian) == "$two 2026.1.2 2026.1.2" ]]
record_of debian 2026.1.2 > "$work/record"
[[ $(head -n1 "$work/record") == "$two 2026.1.2 2026.1.2" ]]
jq -e --slurpfile files "$work/runs/2/tested-2-debian/tested.json" \
  '.repository == "apt/debian" and .run == "2" and .install == "2-debian" and .packages == $files[0].packages' \
  <(sed -n 2p "$work/record") > /dev/null
echo 'pass the next run adds the record and the packages lost in a crash although Early already has the set'

cp "$work/events" "$work/events-recorded"
publish debian "$two" 2
cmp "$work/events" "$work/events-recorded"
kept=$work/releases/v2026.1.2/set-debian.gpg
cp "$kept" "$work/record-good"
sed '2s/"size":[0-9]*/"size":1/' "$work/record" | gpg --batch --yes --sign -u release -o "$kept"
if publish debian "$two" 2 > "$work/differs" 2>&1; then exit 1; fi
grep -q 'records another set' "$work/differs"
cp "$work/record" "$kept"
if publish debian "$two" 2 > "$work/differs" 2>&1; then exit 1; fi
grep -q 'invalid signature on v2026.1.2/set-debian.gpg' "$work/differs"
cp "$work/record-good" "$kept"
echo 'pass a later run keeps the record it finds, and fails on one that differs or is unsigned'

publish debian "$three" 3 & first=$!
publish debian "$three" 3 & second=$!
wait "$first"
wait "$second"
[[ $(current debian) == "$three 2026.1.3 2026.1.3" && $(grep -c '^mac 2026.1.3$' "$work/events") == 1 ]]
[[ $(grep -c '^uploaded debian/andromeda_2026.1.3_all.deb$' "$work/events") == 1 ]]
[[ $(grep -c '^uploaded v2026.1.3/set-debian.gpg$' "$work/events") == 1 ]]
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

stable() (
  cd "$(mktemp -d "$work/stable.XXXXXX")"
  git clone -q "$work/origin" -b main checkout
  cd checkout
  tools/freeze-stable.sh "$@"
)

proof() {
  local run=$work/runs/$1 sha=$2 result=${3:-success}
  mkdir -p "$run/e2e-complete-$sha"
  printf '%s 1\n' "$sha" > "$run/e2e-complete-$sha/e2e-complete"
  jq -n --arg result "$result" '{event:"workflow_dispatch", path:".github/workflows/e2e.yml", head_branch:"main",
    repository:{full_name:"test/desktop"}, head_repository:{full_name:"test/desktop"},
    status:"completed", conclusion:$result, run_attempt:1}' > "$run/run.json"
}

stable_version() { awk '$1 == "Version:" {print $2}' "$work/releases/$1/Packages" | sort -u; }
refuse() {
  local message=$1
  shift
  if "$@" > "$work/refused" 2>&1 || ! grep -Fq "$message" "$work/refused"; then
    cat "$work/refused" >&2
    exit 1
  fi
}

# All-system workflow preflight uses signed Early records, not just the shared SHA/version tag.
# The Arch signed fixture is enough for this metadata gate even on a host without repo-add.
# It does not stand in for the separate Arch package/index test below.
refuse "arch: Early never published $two on this system" stable verify all "$two"
coherent=$work/releases/v2026.1.2
record_of ubuntu 2026.1.2 > "$work/ubuntu-coherent"
{ head -n1 "$work/ubuntu-coherent"; sed -n '2p' "$work/ubuntu-coherent" | jq -c '.repository = "arch/repo"'; } |
  gpg --batch --yes --sign -u release -o "$coherent/set-arch.gpg"
cp "$coherent/set-ubuntu.gpg" "$work/ubuntu-coherent.gpg"
cp "$coherent/set-debian.gpg" "$work/debian-coherent.gpg"
cp "$work/events" "$work/coherence-before"
expected_two=$(unset RELEASE_GPG_KEY; stable verify all "$two")
jq -e '.tag == "v2026.1.2" and .libdesk == "2026.1.2" and .run == "2" and (.records | keys == ["arch","debian","ubuntu"])' \
  <<< "$expected_two" > /dev/null
# An Ubuntu run B for the same commit and version must not mix with Arch and Debian's run A.
{ head -n1 "$work/ubuntu-coherent"; sed -n '2p' "$work/ubuntu-coherent" | jq -c '.run = "22"'; } |
  gpg --batch --yes --sign -u release -o "$coherent/set-ubuntu.gpg"
refuse 'incoherent Early set' stable verify all "$two"
rm "$coherent/set-debian.gpg"
cp "$work/ubuntu-coherent.gpg" "$coherent/set-ubuntu.gpg"
refuse "debian: Early never published $two on this system" stable verify all "$two"
cp "$work/debian-coherent.gpg" "$coherent/set-debian.gpg"
( unset RELEASE_GPG_KEY; stable verify all "$two" )
cmp "$work/events" "$work/coherence-before"
[[ ! -e $work/releases/stable && ! -e $work/releases/stable-debian ]]
echo 'pass all-system preflight rejects missing and mixed package runs, and accepts a coherent catch-up without publishing'
rm "$coherent/set-arch.gpg"

five=$(run_for 5 2026.1.5)
test_file="$work/runs/5/apt-26.04-1/andromeda_2026.1.5_all.deb"
cp "$test_file" "$work/good-deb"
sed 's/26.04/26.05/' "$work/good-deb" > "$test_file"
refuse 'SHA-256 differ from the tested set' publish ubuntu "$five" 5
cp "$work/good-deb" "$test_file"
publish ubuntu "$five" 5
proof 51 "$five" failure
refuse 'no passed complete E2E run' stable promote ubuntu "$five"
mv "$work/runs/51/e2e-complete-$five" "$work/named-run"
refuse 'no passed complete E2E run' stable promote ubuntu "$five"
[[ ! -e $work/releases/stable ]]
proof 52 "$five"
proof 41 "$four"
refuse "ubuntu: Early never published $four on this system" stable promote ubuntu "$four"
PUBLISH=false stable promote ubuntu "$five"
[[ ! -e $work/releases/stable ]]
stable promote ubuntu "$five"
refuse "debian: Early never published $five on this system" stable promote debian "$five"
[[ $(stable_version stable) == 2026.1.5 && ! -e $work/releases/stable-debian ]]
echo 'pass one system promotes while another is behind, and failed or partial E2E cannot promote'

publish debian "$five" 5
cp "$work/events" "$work/late-before"
stable promote ubuntu "$five"
cmp "$work/late-before" "$work/events"
stable promote debian "$five"
[[ $(stable_version stable-debian) == 2026.1.5 ]]
echo 'pass a late system can promote without changing a system already on that commit'

# Existing same-SHA Stable generations must match preflight too, not return early on the SHA alone.
set_five=$work/releases/v2026.1.5
record_of ubuntu 2026.1.5 > "$work/ubuntu-five"
{ head -n1 "$work/ubuntu-five"; sed -n '2p' "$work/ubuntu-five" | jq -c '.repository = "arch/repo"'; } |
  gpg --batch --yes --sign -u release -o "$set_five/set-arch.gpg"
expected_five=$(stable verify all "$five")
cp "$work/events" "$work/pin-before"
STABLE_EXPECTED_SET="$expected_five" stable promote ubuntu "$five"
cmp "$work/events" "$work/pin-before"
# Simulate a coherent Early set from A while the already-frozen legacy index still names B.
for system in arch ubuntu debian; do
  cp "$set_five/set-$system.gpg" "$work/record-$system-before"
  record_of "$system" 2026.1.5 > "$work/record-$system-five"
  { head -n1 "$work/record-$system-five"; sed -n '2p' "$work/record-$system-five" | jq -c '.run = "55"'; } |
    gpg --batch --yes --sign -u release -o "$set_five/set-$system.gpg"
done
other_five=$(stable verify all "$five")
STABLE_EXPECTED_SET="$other_five" refuse 'differs from the coherent Early proof' stable promote ubuntu "$five"
cmp "$work/events" "$work/pin-before"
for system in arch ubuntu debian; do
  cp "$work/record-$system-before" "$set_five/set-$system.gpg"
done
rm "$set_five/set-arch.gpg"
echo 'pass an already-current Stable generation cannot silently disagree with the pinned Early set'

six=$(run_for 6 2026.1.6)
publish ubuntu "$six" 6
publish debian "$six" 6
proof 61 "$six"
# The checked set is pinned, so replacing a signed receipt after selection cannot race publication.
set_six=$work/releases/v2026.1.6
record_of ubuntu 2026.1.6 > "$work/ubuntu-six"
{ head -n1 "$work/ubuntu-six"; sed -n '2p' "$work/ubuntu-six" | jq -c '.repository = "arch/repo"'; } |
  gpg --batch --yes --sign -u release -o "$set_six/set-arch.gpg"
expected_six=$(stable verify all "$six")
cp "$set_six/set-ubuntu.gpg" "$work/ubuntu-six-original"
{ head -n1 "$work/ubuntu-six"; sed -n '2p' "$work/ubuntu-six" | jq -c '.packages[0].size += 1'; } |
  gpg --batch --yes --sign -u release -o "$set_six/set-ubuntu.gpg"
cp "$work/events" "$work/replace-before"
STABLE_EXPECTED_SET="$expected_six" refuse 'differs from the coherent Early proof (record bytes)' stable promote ubuntu "$six"
cmp "$work/events" "$work/replace-before"
cp "$work/ubuntu-six-original" "$set_six/set-ubuntu.gpg"
echo 'pass a changed receipt after preflight cannot enter Stable'
seven=$(run_for 7 2026.1.7)
eight=$(run_for 8 2026.1.8)
publish ubuntu "$seven" 7
publish ubuntu "$eight" 8
CUT=overtake OVERTAKE="work=$work; publish debian $eight 8" publish debian "$seven" 7
[[ $(current debian) == "$eight 2026.1.8 2026.1.8" && ! -e $work/releases/v2026.1.7/set-debian.gpg ]]
[[ -e $work/releases/v2026.1.8/set-debian.gpg ]]
echo 'pass a set that a newer publication overtook before Early listed it gets no record'

set_release=$work/releases/v2026.1.6
record=$set_release/set-debian.gpg
package=andromeda_2026.1.6_all.deb
cp -r "$set_release" "$work/good-set"
restore_set() { rm "$set_release/"* && cp "$work/good-set/"* "$set_release/"; }
record_of debian 2026.1.6 > "$work/record"
theirs=$work/theirs
mkdir -m 700 "$theirs"
gpg --homedir "$theirs" --batch --quiet --passphrase '' --quick-gen-key theirs ed25519 sign
gpg --batch --quiet --import <<< "$(gpg --homedir "$theirs" --armor --export)"

rm "$record"
refuse "debian: Early never published $six on this system" stable promote debian "$six"
cp "$set_release/set-ubuntu.gpg" "$record"
refuse 'the signed record has no tested package list for apt/debian' stable promote debian "$six"
cp "$work/releases/v2026.1.5/set-debian.gpg" "$record"
refuse "the signed record is for $five, expected $six" stable promote debian "$six"
sed '1s/ 2026\.1\.6 / 2026.1.5 /' "$work/record" | gpg --batch --yes --sign -u release -o "$record"
refuse 'records v2026.1.5' stable promote debian "$six"
cp "$work/record" "$record"
refuse 'invalid signature on v2026.1.6/set-debian.gpg' stable promote debian "$six"
gpg --homedir "$theirs" --batch --yes --sign -o "$record" "$work/record"
refuse 'invalid signature on v2026.1.6/set-debian.gpg' stable promote debian "$six"
restore_set
printf 'more\n' >> "$set_release/set-debian-$package"
refuse 'SHA-256 differ from the tested set' stable promote debian "$six"
restore_set
sed 's/testing/testinh/' "$work/good-set/set-debian-$package" > "$set_release/set-debian-$package"
refuse 'SHA-256 differ from the tested set' stable promote debian "$six"
restore_set
rm "$set_release/set-debian-$package"
refuse 'SHA-256 differ from the tested set' stable promote debian "$six"
restore_set
cp "$set_release/set-debian-$package" "$set_release/set-debian-andromeda-extra_2026.1.6_all.deb"
refuse 'SHA-256 differ from the tested set' stable promote debian "$six"
restore_set
[[ $(stable_version stable-debian) == 2026.1.5 ]]
echo 'pass Stable refuses a missing, forged, stale or foreign record and an extra, missing, wrong-size or wrong-hash package'

[[ $(current repo) == "$eight 2026.1.8 2026.1.8" ]]
CUT=stable-before-index refuse 'ubuntu: promote' stable promote ubuntu "$six"
[[ $(stable_version stable) == 2026.1.5 && -e $work/releases/stable/$package ]]
refuse 'was never Stable' stable rollback ubuntu "$six"
STABLE_EXPECTED_SET="$expected_six" stable promote ubuntu "$six"
cmp "$work/runs/6/apt-26.04-1/$package" "$work/releases/stable/$package"
CUT=stable-clients refuse 'debian: promote' stable promote debian "$six"
stable promote debian "$six"
[[ $(stable_version stable-debian) == 2026.1.6 ]]
echo 'pass a tested set is promoted after Early moved on by two releases, and an interrupted promotion is repaired'

refuse 'promotion cannot move it' stable promote ubuntu "$five"
kept=$work/releases/v2026.1.5/set-ubuntu-andromeda_2026.1.5_all.deb
cp "$kept" "$work/kept-good"
printf 'different\n' > "$kept"
refuse 'SHA-256 differ from the tested set' stable rollback ubuntu "$five"
cp "$work/kept-good" "$kept"
stable rollback ubuntu "$five"
[[ $(stable_version stable) == 2026.1.5 && $(stable_version stable-debian) == 2026.1.6 ]]
cmp "$work/releases/stable/andromeda_2026.1.5_all.deb" "$work/kept-good"
[[ -z $(compgen -G "$work/releases/v*/stable-*") ]]
echo 'pass explicit rollback takes the previously Stable set from its core release, for the requested system only'

nine=$(EDITOR_VERSION=2026.1.9 run_for 9 2026.1.9)
publish ubuntu "$nine" 9
proof 91 "$nine"
mkfifo "$work/first-ready" "$work/first-go" "$work/second-ready" "$work/second-go"
CUT=hold stable promote ubuntu "$nine" > "$work/first-log" 2>&1 & first=$!
event=$(timeout 30 cat "$work/first-ready") || { cat "$work/first-log"; exit 1; }
[[ $event == ready ]]
WAIT_LOCK=yes stable promote ubuntu "$nine" > "$work/second-log" 2>&1 & second=$!
event=$(timeout 30 cat "$work/second-ready") || { cat "$work/second-log"; exit 1; }
[[ $event == waiting && $(stable_version stable) == 2026.1.5 ]]
echo go > "$work/first-go"
wait "$first"
echo go > "$work/second-go"
wait "$second"
[[ $(grep -c "^uploaded stable/index-apt-.*-$nine.gpg$" "$work/events") == 1 ]]
[[ $(stable_version stable) == 2026.1.9 ]]
[[ ! -e $work/releases/stable/andromeda_2026.1.6_all.deb ]]
echo 'pass simultaneous promotions serialize and publish one signed generation'

if command -v repo-add > /dev/null && command -v vercmp > /dev/null; then
  arch_package() {
    local dir=$1 name=$2 version=$3
    mkdir -p "$dir"
    printf 'pkgname = %s\npkgver = %s\npkgdesc = t\nsize = 1\narch = any\nbuilddate = 1\n' "$name" "$version" > "$dir/.PKGINFO"
    tar -C "$dir" --zstd -cf "$dir/$name-$version-any.pkg.tar.zst" .PKGINFO
  }
  arch_package "$work/arch-seed" andromeda 2026.1.4-1
  arch_package "$work/arch-seed" andromeda-libdesk-git 2026.1.4-1
  (
    cd "$work/arch-seed"
    repo-add --sign andromeda.db.tar.gz ./*.pkg.tar.zst
    cp -L andromeda.* ./*.pkg.tar.zst "$work/releases/repo/"
  )
  dir=$work/runs/9
  arch_package "$dir/core-1" andromeda 2026.1.9-1
  arch_package "$dir/arch-1" andromeda-libdesk-git 2026.1.9-1
  arch_package "$dir/arch-1" andromeda-editor-git 1:2026.1.9-1
  mkdir "$dir/symbols-apps-arch-1" "$dir/tested-9-arch"
  echo arch > "$dir/symbols-apps-arch-1/apps-arch.tar"
  tools/collect-artifacts.sh "$dir/arch" "$dir/"{arch,core}-1/*.pkg.tar.zst
  tools/repo-check.py arch "$dir/arch" --local-assets > "$dir/arch/files.json"
  jq -n --slurpfile files "$dir/arch/files.json" '{plan: "release-plan-1", apps: "arch-1", core: "core-1",
    app_symbols: "symbols-apps-arch-1", core_symbols: "", packages: $files[0]}' > "$dir/tested-9-arch/tested.json"
  publish arch "$nine" 9
  arch_file=andromeda-2026.1.9-1-any.pkg.tar.zst
  kept=$work/releases/v2026.1.9/set-arch-$arch_file
  cp "$kept" "$work/kept-good"
  printf 'tampered\n' >> "$kept"
  refuse 'SHA-256 differ from the tested set' stable promote arch "$nine"
  cp "$work/kept-good" "$kept"
  cp "$work/events" "$work/dry-before"
  PUBLISH=false stable promote arch "$nine"
  cmp "$work/dry-before" "$work/events"
  stable promote arch "$nine"
  cmp "$dir/core-1/$arch_file" "$work/releases/stable/$arch_file"
  cmp "$dir/arch-1/andromeda-editor-git-1:2026.1.9-1-any.pkg.tar.zst" \
    "$work/releases/stable/andromeda-editor-git-1.2026.1.9-1-any.pkg.tar.zst"
  gpg --batch --verify "$work/releases/stable/$arch_file.sig" "$work/releases/stable/$arch_file"
  tar -tzf "$work/releases/stable/andromeda.db.tar.gz" | grep -qx 'andromeda-2026.1.9-1/'
  echo 'pass Arch keeps and records its own set and promotes independently on the shared Stable release'
fi

mkdir "$work/standalone"
printf 'Package: andromeda-terminal\nVersion: 2026.1.9\nArchitecture: all\n' > "$work/standalone/andromeda-terminal_2026.1.9_all.deb"
tools/repo-publish.sh apt repo "$work/standalone"
[[ $(current repo) == "$nine 2026.1.9 2026.1.9" ]]
echo 'pass a standalone app preserves the coordinated fact'

echo different > "$work/standalone/andromeda_2026.1.1_all.deb"
if KEEP_RELEASE_ASSETS=true tools/release-publish.sh v2026.1.1 - 2026.1.1 "$work/standalone/andromeda_2026.1.1_all.deb" \
  > "$work/conflict" 2>&1; then
  exit 1
fi
grep -q 'exists with different bytes' "$work/conflict"
cmp "$work/runs/1/apt-26.04-1/andromeda_2026.1.1_all.deb" "$work/releases/v2026.1.1/andromeda_2026.1.1_all.deb"
echo 'pass a same-name asset with different bytes is rejected'

ten=$(DEBUG_SYSTEM=debian run_for 10 2026.1.10)
publish debian "$ten" 10
proof 101 "$ten"
PUBLISH=false refuse 'andromeda-dbgsym 2026.1.10 needs andromeda = 0' stable promote debian "$ten"
refuse 'andromeda-dbgsym 2026.1.10 needs andromeda = 0' stable promote debian "$ten"
[[ $(stable_version stable-debian) == 2026.1.6 ]]
echo 'pass Stable rejects an unmet dependency in a debug package'

eleven=$(EDITOR_VERSION=2026.1.2 run_for 11 2026.1.11)
publish ubuntu "$eleven" 11
proof 111 "$eleven"
PUBLISH=false refuse 'index would downgrade andromeda-editor: 2026.1.9 -> 2026.1.2' stable promote ubuntu "$eleven"
refuse 'index would downgrade andromeda-editor: 2026.1.9 -> 2026.1.2' stable promote ubuntu "$eleven"
[[ $(stable_version stable) == 2026.1.9 ]]
echo 'pass Stable refuses a tested set that holds an older package than it serves'
