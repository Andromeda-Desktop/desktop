#!/usr/bin/env bash
set -euo pipefail
tools=$(cd "$(dirname "$0")/.." && pwd)
work=$(mktemp -d)
trap 'gpgconf --kill all; rm -rf "$work"' EXIT
export GIT_AUTHOR_NAME=t GIT_AUTHOR_EMAIL=t@example.invalid GIT_COMMITTER_NAME=t GIT_COMMITTER_EMAIL=t@example.invalid
export FIXTURE=$work PATH=$work/bin:$PATH GITHUB_REPOSITORY=test/desktop GNUPGHOME=$work/gnupg
mkdir -p "$work/bin" "$work/repo/tools" "$work/releases/"{repo,debian} "$work/locks" "$work/runs"
mkdir -m 700 "$GNUPGHOME"
touch "$work/releases/"{repo,debian}/Packages
cp "$tools/"{app-release-version,collect-artifacts,freeze-stable,publish-lock,release-assets,release-coordinated,release-notes,release-publish,repo-publish,repo-stable,stable-e2e}.sh "$tools/repo-check.py" "$work/repo/tools/"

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
        if tag.startswith("stable"):
            assert "--latest=false" in args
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
PUBLISH=false stable promote ubuntu "$five"
[[ ! -e $work/releases/stable ]]
stable promote ubuntu "$five"
refuse 'the signed index is for' stable promote debian "$five"
[[ $(stable_version stable) == 2026.1.5 && ! -e $work/releases/stable-debian ]]
echo 'pass one system promotes while another is behind, and failed or partial E2E cannot promote'

publish debian "$five" 5
cp "$work/events" "$work/late-before"
stable promote ubuntu "$five"
cmp "$work/late-before" "$work/events"
stable promote debian "$five"
[[ $(stable_version stable-debian) == 2026.1.5 ]]
echo 'pass a late system can promote without changing a system already on that commit'

six=$(run_for 6 2026.1.6)
publish ubuntu "$six" 6
publish debian "$six" 6
proof 61 "$six"

early=$work/releases/debian
cp -r "$early" "$work/good-early"
restore_early() { cp "$work/good-early/"* "$early/"; }
resign_early() (
  cd "$early"
  gpg --batch --yes --decrypt -o "$work/early.tar" index-apt.gpg 2> /dev/null
  tar -xOf "$work/early.tar" coordinated-release > coordinated-release
  gzip -kf9 Packages
  apt-ftparchive release . > Release
  gpg --batch --yes --clearsign -o InRelease Release
  gpg --batch --yes --armor --detach-sign -o Release.gpg Release
  tar -cf - Packages coordinated-release | gpg --batch --yes --sign -o index-apt.gpg
  rm coordinated-release
)
package=andromeda_2026.1.6_all.deb
cp "$work/releases/repo/"{Packages,Packages.gz,Release,Release.gpg,InRelease,index-apt.gpg} "$early/"
refuse 'the signed index has no tested package list for apt/debian' stable promote debian "$six"
restore_early
printf 'more\n' >> "$early/$package"
refuse 'SHA-256 differ from the tested set' stable promote debian "$six"
restore_early
sed 's/testing/testinh/' "$work/good-early/$package" > "$early/$package"
refuse 'SHA-256 differ from the tested set' stable promote debian "$six"
restore_early
rm "$early/$package"
refuse 'SHA-256 differ from the tested set' stable promote debian "$six"
restore_early
awk -v RS= -v ORS='\n\n' '!/Package: andromeda-libdesk/' "$early/Packages" > "$work/modified"
cp "$work/modified" "$early/Packages"
resign_early
refuse 'SHA-256 differ from the tested set' stable promote debian "$six"
restore_early
(
  cd "$early"
  printf 'Package: andromeda-extra\nVersion: 2026.1.6\nArchitecture: all\n' > extra.deb
  dpkg-scanpackages . /dev/null > Packages
)
resign_early
refuse 'SHA-256 differ from the tested set' stable promote debian "$six"
rm "$early/extra.deb"
restore_early
printf 'tampered\n' >> "$early/Packages"
refuse 'debian: promote' stable promote debian "$six"
restore_early
printf 'tampered\n' > "$early/index-apt.gpg"
refuse 'debian: promote' stable promote debian "$six"
restore_early
echo 'pass Stable refuses extra, missing, wrong-size, wrong-hash and unsigned Early packages or indexes'

CUT=stable-before-index refuse 'ubuntu: promote' stable promote ubuntu "$six"
[[ $(stable_version stable) == 2026.1.5 && -e $work/releases/stable/$package ]]
refuse 'was never Stable' stable rollback ubuntu "$six"
stable promote ubuntu "$six"
cmp "$work/releases/repo/$package" "$work/releases/stable/$package"
CUT=stable-clients refuse 'debian: promote' stable promote debian "$six"
stable promote debian "$six"
[[ $(stable_version stable-debian) == 2026.1.6 ]]
echo 'pass a crash after package upload leaves the previous Stable set; a crash in index upload is repaired'

refuse 'promotion cannot move it' stable promote ubuntu "$five"
archive=$work/releases/v2026.1.5/stable-ubuntu-andromeda_2026.1.5_all.deb
cp "$archive" "$work/archive-good"
printf 'different\n' > "$archive"
refuse 'SHA-256 differ from the tested set' stable rollback ubuntu "$five"
cp "$work/archive-good" "$archive"
stable rollback ubuntu "$five"
[[ $(stable_version stable) == 2026.1.5 && $(stable_version stable-debian) == 2026.1.6 ]]
cmp "$work/releases/stable/andromeda_2026.1.5_all.deb" "$work/archive-good"
echo 'pass explicit rollback uses the exact previously Stable set for only the requested system'

seven=$(run_for 7 2026.1.7)
publish ubuntu "$seven" 7
proof 71 "$seven"
mkfifo "$work/first-ready" "$work/first-go" "$work/second-ready" "$work/second-go"
CUT=hold stable promote ubuntu "$seven" > "$work/first-log" 2>&1 & first=$!
event=$(timeout 30 cat "$work/first-ready") || { cat "$work/first-log"; exit 1; }
[[ $event == ready ]]
WAIT_LOCK=yes stable promote ubuntu "$seven" > "$work/second-log" 2>&1 & second=$!
event=$(timeout 30 cat "$work/second-ready") || { cat "$work/second-log"; exit 1; }
[[ $event == waiting && $(stable_version stable) == 2026.1.5 ]]
echo go > "$work/first-go"
wait "$first"
echo go > "$work/second-go"
wait "$second"
[[ $(grep -c "^uploaded stable/index-apt-.*-$seven.gpg$" "$work/events") == 1 ]]
[[ $(stable_version stable) == 2026.1.7 ]]
[[ ! -e $work/releases/stable/andromeda_2026.1.6_all.deb ]]
echo 'pass simultaneous promotions serialize and publish one signed generation'

if command -v repo-add > /dev/null && command -v vercmp > /dev/null; then
  arch_packages() {
    local dir=$1 version=$2 name
    mkdir "$dir"
    for name in andromeda andromeda-libdesk-git; do
      printf 'pkgname = %s\npkgver = %s-1\npkgdesc = t\nsize = 1\narch = any\nbuilddate = 1\n' \
        "$name" "$version" > "$dir/.PKGINFO"
      tar -C "$dir" --zstd -cf "$dir/$name-$version-1-any.pkg.tar.zst" .PKGINFO
    done
  }
  arch_packages "$work/arch-seed" 2026.1.4
  (
    cd "$work/arch-seed"
    repo-add --sign andromeda.db.tar.gz ./*.pkg.tar.zst
    cp -L andromeda.* ./*.pkg.tar.zst "$work/releases/repo/"
  )
  arch_packages "$work/arch-new" 2026.1.7
  tools/repo-check.py arch "$work/arch-new" --local-assets > "$work/arch-files.json"
  RELEASE_COMMIT=$seven RELEASE_CORE=2026.1.7 RELEASE_LIBDESK=2026.1.7 RELEASE_RUN=7 RELEASE_INSTALL=7 \
    RELEASE_FILES=$work/arch-files.json tools/repo-publish.sh arch repo "$work/arch-new"
  arch_files=$work/releases/repo/andromeda.files.tar.gz
  cp "$arch_files" "$work/arch-files-good"
  printf 'tampered\n' >> "$arch_files"
  refuse 'invalid signature' stable promote arch "$seven"
  cp "$work/arch-files-good" "$arch_files"
  stable promote arch "$seven"
  arch_file=andromeda-2026.1.7-1-any.pkg.tar.zst
  cmp "$work/releases/repo/$arch_file" "$work/releases/stable/$arch_file"
  gpg --batch --verify "$work/releases/stable/$arch_file.sig" "$work/releases/stable/$arch_file"
  [[ $(stable_version stable) == 2026.1.7 ]]
  echo 'pass the Arch files index must be signed and Arch promotes independently on the shared Stable release'
fi

mkdir "$work/standalone"
printf 'Package: andromeda-terminal\nVersion: 2026.1.9\nArchitecture: all\n' > "$work/standalone/andromeda-terminal_2026.1.9_all.deb"
tools/repo-publish.sh apt repo "$work/standalone"
[[ $(current repo) == "$seven 2026.1.7 2026.1.7" ]]
echo 'pass a standalone app preserves the coordinated fact'

echo different > "$work/standalone/andromeda_2026.1.1_all.deb"
if KEEP_RELEASE_ASSETS=true tools/release-publish.sh v2026.1.1 - 2026.1.1 "$work/standalone/andromeda_2026.1.1_all.deb" \
  > "$work/conflict" 2>&1; then
  exit 1
fi
grep -q 'exists with different bytes' "$work/conflict"
cmp "$work/runs/1/apt-26.04-1/andromeda_2026.1.1_all.deb" "$work/releases/v2026.1.1/andromeda_2026.1.1_all.deb"
echo 'pass a same-name asset with different bytes is rejected'

eight=$(DEBUG_SYSTEM=debian run_for 8 2026.1.8)
publish debian "$eight" 8
proof 81 "$eight"
refuse 'andromeda-dbgsym 2026.1.8 needs andromeda = 0' stable promote debian "$eight"
[[ $(stable_version stable-debian) == 2026.1.6 ]]
echo 'pass Stable rejects an unmet dependency in a debug package'
