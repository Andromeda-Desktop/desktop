#!/usr/bin/env bash
# Checks tools/rpm-repo-publish.sh with a fake gh (and fake RPM tools when absent):
# first/second publish, crash between every pair of steps, two runs at once,
# downgrade and unmet-dependency gates, unsafe asset names, >1h pruning, signing checks, and dry run.
set -uo pipefail
here=$(cd "$(dirname "$0")/.." && pwd)
publish=$here/rpm-repo-publish.sh
checker=$here/../packaging/rpm/repo-check.py
work=$(mktemp -d /var/tmp/rpm-repo-publish-test.XXXX)
trap 'gpgconf --kill all 2>/dev/null || true; gpgconf --homedir "$work/theirs" --kill all 2>/dev/null || true; rm -rf "$work"' EXIT
export GNUPGHOME=$work/gnupg GH_STATE=$work/gh GITHUB_REPOSITORY=test/desktop GH_TOKEN=test
mkdir -m 700 "$GNUPGHOME"
mkdir -p "$work/bin" "$GH_STATE/releases" "$GH_STATE/commits" "$GH_STATE/refs"
export PATH=$work/bin:$PATH
fail=0

cat > "$work/bin/gh" <<'GH'
#!/usr/bin/env bash
set -euo pipefail
enc() { printf '%s' "${1//\//%2F}"; }
now_iso() { date -u +%Y-%m-%dT%H:%M:%SZ; }

if [[ $1 == release ]]; then
  what=$2
  shift 2
  case $what in
    create)
      tag=$1; shift
      rel_dir=$GH_STATE/releases/$(enc "$tag")
      mkdir -p "$rel_dir/assets" "$rel_dir/meta"
      printf '%s\n' "$*" >> "$GH_STATE/creates.log"
      if [[ ! -f $rel_dir/id ]]; then
        id=$(cat "$GH_STATE/next_id" 2>/dev/null || echo 1)
        echo $((id + 1)) > "$GH_STATE/next_id"
        echo "$id" > "$rel_dir/id"
      fi
      ;;
    download)
      tag=$1; shift
      dir=. patterns=()
      while (($#)); do
        case $1 in
          -R) shift 2 ;;
          -D) dir=$2; shift 2 ;;
          -p) patterns+=("$2"); shift 2 ;;
          *) shift ;;
        esac
      done
      rel_dir=$GH_STATE/releases/$(enc "$tag")
      [[ -d $rel_dir/assets ]] || exit 1
      got=
      mkdir -p "$dir"
      for p in "${patterns[@]}"; do
        if [[ -f $rel_dir/assets/$p ]]; then
          cp "$rel_dir/assets/$p" "$dir/$p"
          got=1
        fi
      done
      [[ -n $got ]]
      ;;
    upload)
      tag=$1; shift
      files=()
      while (($#)); do
        case $1 in
          -R) shift 2 ;;
          --clobber) shift ;;
          *) files+=("$1"); shift ;;
        esac
      done
      rel_dir=$GH_STATE/releases/$(enc "$tag")
      [[ -d $rel_dir/assets ]] || exit 1
      for f in "${files[@]}"; do
        base=$(basename "$f")
        if [[ -n ${FAIL_AT_UPLOAD:-} ]]; then
          sent=$(cat "$GH_STATE/sent" 2>/dev/null || echo 0)
          if ((sent >= FAIL_AT_UPLOAD)); then
            exit 1
          fi
          echo $((sent + 1)) > "$GH_STATE/sent"
        fi
        if [[ -n ${HOLD_LOCK_FILE:-} && ! -f $GH_STATE/held_once ]]; then
          : > "$GH_STATE/held_once"
          for _ in $(seq 100); do
            [[ -f $HOLD_LOCK_FILE ]] && break
            /usr/bin/sleep 0.02
          done
        fi
        cp "$f" "$rel_dir/assets/$base"
        if [[ ! -f $rel_dir/meta/$base.id ]]; then
          aid=$(cat "$GH_STATE/next_aid" 2>/dev/null || echo 100)
          echo $((aid + 1)) > "$GH_STATE/next_aid"
          echo "$aid" > "$rel_dir/meta/$base.id"
        fi
        now_iso > "$rel_dir/meta/$base.ts"
        printf '%s %s\n' "$tag" "$base" >> "$GH_STATE/uploads.log"
      done
      ;;
    *) exit 2 ;;
  esac
  exit 0
fi

method=GET
args=()
while (($#)); do
  case $1 in
    api | --paginate) shift ;;
    -X) method=$2; shift 2 ;;
    *) args+=("$1"); shift ;;
  esac
done
endpoint=${args[0]}
query=
fields=()
i=1
while ((i < ${#args[@]})); do
  case ${args[i]} in
    -q) query=${args[i+1]}; i=$((i+2)) ;;
    -f | -F) fields+=("${args[i+1]}"); i=$((i+2)) ;;
    *) i=$((i+1)) ;;
  esac
done
field() {
  local want=$1 f
  for f in "${fields[@]}"; do
    [[ $f == "$want="* ]] && { printf '%s' "${f#*=}"; return 0; }
  done
}

case "$method $endpoint" in
  "GET repos/"*/releases/tags/*)
    enc_tag=${endpoint#*/releases/tags/}
    rel_dir=$GH_STATE/releases/$enc_tag
    [[ -f $rel_dir/id ]] || exit 1
    cat "$rel_dir/id"
    ;;
  "GET repos/"*/releases/*/assets*)
    rid=${endpoint#*/releases/}
    rid=${rid%/assets*}
    for rel_dir in "$GH_STATE/releases"/*; do
      [[ -f $rel_dir/id && $(cat "$rel_dir/id") == "$rid" ]] || continue
      for f in "$rel_dir/assets"/*; do
        [[ -f $f ]] || continue
        base=$(basename "$f")
        aid=$(cat "$rel_dir/meta/$base.id")
        ts=$(cat "$rel_dir/meta/$base.ts")
        case $query in
          '.[].name') echo "$base" ;;
          *updated_at*) echo "$aid $base $ts" ;;
        esac
      done
      exit 0
    done
    exit 1
    ;;
  "DELETE repos/"*/releases/assets/*)
    aid=${endpoint##*/}
    for rel_dir in "$GH_STATE/releases"/*; do
      [[ -d $rel_dir/meta ]] || continue
      for idf in "$rel_dir/meta"/*.id; do
        [[ -f $idf && $(cat "$idf") == "$aid" ]] || continue
        base=$(basename "$idf" .id)
        rm -f "$rel_dir/assets/$base" "$rel_dir/meta/$base.id" "$rel_dir/meta/$base.ts"
        printf '%s\n' "$base" >> "$GH_STATE/deletes.log"
        exit 0
      done
    done
    exit 1
    ;;
  "POST repos/"*/git/trees)
    sha=$(printf '%s-%s-%s' "$$" "$(date +%s%N)" "$RANDOM" | sha1sum | awk '{print $1}')
    echo "$sha"
    ;;
  "POST repos/"*/git/commits)
    sha=$(printf '%s-%s-%s' "$$" "$(date +%s%N)" "$RANDOM" | sha1sum | awk '{print $1}')
    now_iso > "$GH_STATE/commits/$sha"
    echo "$sha"
    ;;
  "GET repos/"*/git/commits/*)
    sha=${endpoint##*/}
    [[ -f $GH_STATE/commits/$sha ]] || exit 1
    cat "$GH_STATE/commits/$sha"
    ;;
  "POST repos/"*/git/refs)
    ref=$(field ref)
    ref=${ref#refs/}
    sha=$(field sha)
    mkdir -p "$(dirname "$GH_STATE/refs/$ref")"
    if mkdir "$GH_STATE/refs/$ref" 2>/dev/null; then
      echo "$sha" > "$GH_STATE/refs/$ref/sha"
      exit 0
    fi
    echo "reference already exists" >&2
    exit 1
    ;;
  "GET repos/"*/git/ref/*)
    ref=${endpoint#*/git/ref/}
    [[ -f $GH_STATE/refs/$ref/sha ]] || exit 1
    cat "$GH_STATE/refs/$ref/sha"
    ;;
  "PATCH repos/"*/git/refs/*)
    ref=${endpoint#*/git/refs/}
    sha=$(field sha)
    [[ -d $GH_STATE/refs/$ref ]] || exit 1
    echo "$sha" > "$GH_STATE/refs/$ref/sha"
    ;;
  "DELETE repos/"*/git/refs/*)
    ref=${endpoint#*/git/refs/}
    rm -rf "$GH_STATE/refs/$ref"
    ;;
  *)
    echo "fake gh: unhandled $method $endpoint" >&2
    exit 1
    ;;
esac
GH

cat > "$work/bin/sleep" <<'SL'
#!/bin/sh
if [ "${1:-0}" = "15" ]; then
  exec /usr/bin/sleep 0.05
fi
exit 0
SL

cat > "$work/bin/rpmsign" <<'RS'
#!/usr/bin/env bash
set -euo pipefail
while (($#)); do
  case $1 in
    --define) shift 2 ;;
    --addsign) shift ;;
    *) printf 'signed=yes\n' >> "$1" ;;
  esac
done
RS

cat > "$work/bin/rpmdev-vercmp" <<'VC'
#!/usr/bin/env python3
import re, sys

def split_evr(s):
    if ":" in s:
        e, rest = s.split(":", 1)
    else:
        e, rest = "0", s
    if "-" in rest:
        v, r = rest.rsplit("-", 1)
    else:
        v, r = rest, "0"
    return int(e or 0), v, r

def cmp_seg(a, b):
    pat = re.compile(r"[0-9]+|[A-Za-z]+|~|\^")
    ta = pat.findall(a)
    tb = pat.findall(b)
    for i in range(max(len(ta), len(tb))):
        if i >= len(ta):
            return -1 if tb[i] != "~" else 1
        if i >= len(tb):
            return 1 if ta[i] != "~" else -1
        x, y = ta[i], tb[i]
        if x == y:
            continue
        if x == "~":
            return -1
        if y == "~":
            return 1
        if x == "^":
            return -1
        if y == "^":
            return 1
        if x.isdigit() and y.isdigit():
            return -1 if int(x) < int(y) else 1
        if x.isdigit():
            return 1
        if y.isdigit():
            return -1
        return -1 if x < y else 1
    return 0

a, b = split_evr(sys.argv[1]), split_evr(sys.argv[2])
c = (1 if a[0] > b[0] else -1) if a[0] != b[0] else (cmp_seg(a[1], b[1]) or cmp_seg(a[2], b[2]))
sys.exit(0 if c == 0 else (11 if c > 0 else 12))
VC

cat > "$work/bin/createrepo_c" <<'CR'
#!/usr/bin/env python3
import gzip, hashlib, io, os, sys, time, xml.etree.ElementTree as ET

COMMON_NS = "http://linux.duke.edu/metadata/common"
RPM_NS = "http://linux.duke.edu/metadata/rpm"
REPO_NS = "http://linux.duke.edu/metadata/repo"
FL_NS = "http://linux.duke.edu/metadata/filelists"
OT_NS = "http://linux.duke.edu/metadata/other"

args = [a for a in sys.argv[1:] if not a.startswith("-")]
repo_dir = args[0]
repodata = os.path.join(repo_dir, "repodata")
os.makedirs(repodata, exist_ok=True)
pkgs = []
for root_dir, _, files in os.walk(repo_dir):
    if root_dir == repodata or root_dir.startswith(repodata + os.sep):
        continue
    for fn in sorted(files):
        if fn.endswith(".rpm"):
            full = os.path.join(root_dir, fn)
            rel = os.path.relpath(full, repo_dir).replace(os.sep, "/")
            pkgs.append((full, rel))

ET.register_namespace("", COMMON_NS)
ET.register_namespace("rpm", RPM_NS)
p_root = ET.Element(f"{{{COMMON_NS}}}metadata", {"packages": str(len(pkgs))})
fl_root = ET.Element(f"{{{FL_NS}}}filelists", {"packages": str(len(pkgs))})
ot_root = ET.Element(f"{{{OT_NS}}}otherdata", {"packages": str(len(pkgs))})

for full, rel in pkgs:
    raw = open(full, "rb").read()
    pid = hashlib.sha256(raw).hexdigest()
    kv = {}
    reqs = []
    provs = []
    for line in raw.decode("utf-8").splitlines():
        k, v = line.split("=", 1)
        if k == "require":
            reqs.append(v)
        elif k == "provide":
            provs.append(v)
        else:
            kv[k] = v
    pkg = ET.SubElement(p_root, f"{{{COMMON_NS}}}package", {"type": "rpm"})
    ET.SubElement(pkg, f"{{{COMMON_NS}}}name").text = kv["name"]
    ET.SubElement(pkg, f"{{{COMMON_NS}}}arch").text = kv["arch"]
    ET.SubElement(pkg, f"{{{COMMON_NS}}}version", {"epoch": kv.get("epoch", "0"), "ver": kv["ver"], "rel": kv["rel"]})
    ET.SubElement(pkg, f"{{{COMMON_NS}}}checksum", {"type": "sha256", "pkgid": "YES"}).text = pid
    ET.SubElement(pkg, f"{{{COMMON_NS}}}location", {"href": rel})
    fmt = ET.SubElement(pkg, f"{{{COMMON_NS}}}format")
    pr = ET.SubElement(fmt, f"{{{RPM_NS}}}provides")
    for p in provs:
        ET.SubElement(pr, f"{{{RPM_NS}}}entry", {"name": p})
    rq = ET.SubElement(fmt, f"{{{RPM_NS}}}requires")
    for r in reqs:
        ET.SubElement(rq, f"{{{RPM_NS}}}entry", {"name": r})
    ET.SubElement(fl_root, f"{{{FL_NS}}}package", {"pkgid": pid, "name": kv["name"], "arch": kv["arch"]})
    ET.SubElement(ot_root, f"{{{OT_NS}}}package", {"pkgid": pid, "name": kv["name"], "arch": kv["arch"]})

def write_gz(dtype, root, default_ns, extra_ns):
    ET.register_namespace("", default_ns)
    for k, v in extra_ns.items():
        ET.register_namespace(k, v)
    xml_bytes = ET.tostring(root, encoding="utf-8", xml_declaration=True) + b"\n"
    buf = io.BytesIO()
    with gzip.GzipFile(filename="", mode="wb", fileobj=buf, mtime=0) as gz:
        gz.write(xml_bytes)
    comp = buf.getvalue()
    csum = hashlib.sha256(comp).hexdigest()
    osum = hashlib.sha256(xml_bytes).hexdigest()
    fn = f"{csum}-{dtype}.xml.gz"
    open(os.path.join(repodata, fn), "wb").write(comp)
    el = ET.Element(f"{{{REPO_NS}}}data", {"type": dtype})
    ET.SubElement(el, f"{{{REPO_NS}}}checksum", {"type": "sha256"}).text = csum
    ET.SubElement(el, f"{{{REPO_NS}}}open-checksum", {"type": "sha256"}).text = osum
    ET.SubElement(el, f"{{{REPO_NS}}}location", {"href": f"repodata/{fn}"})
    ET.SubElement(el, f"{{{REPO_NS}}}timestamp").text = str(int(time.time()))
    ET.SubElement(el, f"{{{REPO_NS}}}size").text = str(len(comp))
    ET.SubElement(el, f"{{{REPO_NS}}}open-size").text = str(len(xml_bytes))
    return el

ts = str(int(time.time()))
rmd = ET.Element(f"{{{REPO_NS}}}repomd")
ET.SubElement(rmd, f"{{{REPO_NS}}}revision").text = ts
rmd.append(write_gz("primary", p_root, COMMON_NS, {"rpm": RPM_NS}))
rmd.append(write_gz("filelists", fl_root, FL_NS, {}))
rmd.append(write_gz("other", ot_root, OT_NS, {}))
ET.register_namespace("", REPO_NS)
ET.register_namespace("rpm", RPM_NS)
open(os.path.join(repodata, "repomd.xml"), "wb").write(ET.tostring(rmd, encoding="utf-8", xml_declaration=True) + b"\n")
CR

cat > "$work/bin/mergerepo_c" <<'MR'
#!/usr/bin/env python3
import gzip, hashlib, io, os, sys, time, xml.etree.ElementTree as ET

COMMON_NS = "http://linux.duke.edu/metadata/common"
RPM_NS = "http://linux.duke.edu/metadata/rpm"
REPO_NS = "http://linux.duke.edu/metadata/repo"
FL_NS = "http://linux.duke.edu/metadata/filelists"
OT_NS = "http://linux.duke.edu/metadata/other"

outdir = None
repos = []
i = 1
while i < len(sys.argv):
    if sys.argv[i] == "--outputdir":
        outdir = sys.argv[i + 1]; i += 2
    elif sys.argv[i] == "--repo":
        repos.append(sys.argv[i + 1]); i += 2
    else:
        i += 1

def read_type(repo, dtype):
    rmd = ET.parse(os.path.join(repo, "repodata", "repomd.xml")).getroot()
    for d in rmd.findall(f"{{{REPO_NS}}}data"):
        if d.get("type") == dtype:
            href = d.find(f"{{{REPO_NS}}}location").get("href")
            with gzip.open(os.path.join(repo, href), "rb") as fh:
                return ET.parse(fh).getroot()
    raise RuntimeError(f"missing {dtype}")

repodata = os.path.join(outdir, "repodata")
os.makedirs(repodata, exist_ok=True)
rmd = ET.Element(f"{{{REPO_NS}}}repomd")
ET.SubElement(rmd, f"{{{REPO_NS}}}revision").text = str(int(time.time()))

for dtype, ns, tag, extra in [
    ("primary", COMMON_NS, "metadata", {"rpm": RPM_NS}),
    ("filelists", FL_NS, "filelists", {}),
    ("other", OT_NS, "otherdata", {}),
]:
    merged = ET.Element(f"{{{ns}}}{tag}")
    for repo in repos:
        root = read_type(repo, dtype)
        for child in list(root):
            merged.append(child)
    merged.set("packages", str(len(list(merged))))
    ET.register_namespace("", ns)
    for k, v in extra.items():
        ET.register_namespace(k, v)
    raw = ET.tostring(merged, encoding="utf-8", xml_declaration=True) + b"\n"
    buf = io.BytesIO()
    with gzip.GzipFile(filename="", mode="wb", fileobj=buf, mtime=0) as gz:
        gz.write(raw)
    comp = buf.getvalue()
    csum = hashlib.sha256(comp).hexdigest()
    osum = hashlib.sha256(raw).hexdigest()
    fn = f"{csum}-{dtype}.xml.gz"
    open(os.path.join(repodata, fn), "wb").write(comp)
    el = ET.Element(f"{{{REPO_NS}}}data", {"type": dtype})
    ET.SubElement(el, f"{{{REPO_NS}}}checksum", {"type": "sha256"}).text = csum
    ET.SubElement(el, f"{{{REPO_NS}}}open-checksum", {"type": "sha256"}).text = osum
    ET.SubElement(el, f"{{{REPO_NS}}}location", {"href": f"repodata/{fn}"})
    ET.SubElement(el, f"{{{REPO_NS}}}timestamp").text = str(int(time.time()))
    ET.SubElement(el, f"{{{REPO_NS}}}size").text = str(len(comp))
    ET.SubElement(el, f"{{{REPO_NS}}}open-size").text = str(len(raw))
    rmd.append(el)

ET.register_namespace("", REPO_NS)
ET.register_namespace("rpm", RPM_NS)
open(os.path.join(repodata, "repomd.xml"), "wb").write(ET.tostring(rmd, encoding="utf-8", xml_declaration=True) + b"\n")
MR

chmod +x "$work/bin"/*

key_of() {
  gpg --batch --passphrase '' --quick-gen-key "$1" ed25519 sign
  gpg --batch --armor --export-secret-keys "$1"
  gpg --batch --yes --delete-secret-and-public-key "$(gpg --list-keys --with-colons "$1" | awk -F: '/^fpr/ { print $10; exit }')"
}
RELEASE_GPG_KEY=$(key_of release 2>/dev/null)
other=$(key_of other 2>/dev/null)
export RELEASE_GPG_KEY

meta_dir=$GH_STATE/releases/rpm%2Ffedora-45%2Frepodata
pkg_dir=$GH_STATE/releases/rpm%2Ffedora-45%2Fpackages

mk_rpm() {
  local dir=$1 name=$2 ver=$3 rel=${4:-1.fc45} arch=${5:-x86_64} req=${6:-}
  mkdir -p "$dir"
  local file="$dir/$name-$ver-$rel.$arch.rpm"
  printf 'name=%s\nver=%s\nrel=%s\narch=%s\nepoch=0\n' "$name" "$ver" "$rel" "$arch" > "$file"
  [[ -z $req ]] || printf 'require=%s\n' "$req" >> "$file"
}

run_pub() {
  (cd "$work" && env "$@" "$publish" fedora-45 "$SRC") > "$work/log" 2>&1
}

listed() {
  local d=$1
  python3 -c '
import gzip, os, sys, xml.etree.ElementTree as ET
CN = "http://linux.duke.edu/metadata/common"
RN = "http://linux.duke.edu/metadata/repo"
rmd = ET.parse(os.path.join(sys.argv[1], "repomd.xml")).getroot()
href = next(d.find(f"{{{RN}}}location").get("href") for d in rmd.findall(f"{{{RN}}}data") if d.get("type") == "primary")
with gzip.open(os.path.join(sys.argv[1], os.path.basename(href)), "rb") as fh:
    root = ET.parse(fh).getroot()
items = []
for p in root.findall(f"{{{CN}}}package"):
    n = p.findtext(f"{{{CN}}}name")
    v = p.find(f"{{{CN}}}version")
    loc = p.find(f"{{{CN}}}location").get("href")
    items.append(f"{n} {v.get(\"ver\")}-{v.get(\"rel\")} {loc}")
print(",".join(sorted(items)))
' "$d"
}

repo_valid_sig() {
  local d=$1
  [[ -f $d/repomd.xml && -f $d/repomd.xml.asc ]] || return 1
  gpg --batch --verify "$d/repomd.xml.asc" "$d/repomd.xml" > /dev/null 2>&1
}

expect() {
  if [[ $2 == "$3" ]]; then
    echo "pass $1"
  else
    echo "FAIL $1: expected [$2], got [$3]"
    sed 's/^/  /' "$work/log"
    fail=1
  fi
}

reset_state() {
  rm -rf "$GH_STATE"
  mkdir -p "$GH_STATE/releases" "$GH_STATE/commits" "$GH_STATE/refs"
}

mk_rpm "$work/a" one 1
mk_rpm "$work/b" two 1
mk_rpm "$work/c" three 1
mk_rpm "$work/d" one 2
mk_rpm "$work/e" one 3
mk_rpm "$work/f" one 4
mk_rpm "$work/down" one 1
mk_rpm "$work/baddep" broken 1 1.fc45 x86_64 andromeda-missing
mk_rpm "$work/planted" planted 9

# 1. Dry run leaves remote untouched and writes signed repo-out.
reset_state
SRC=$work/a
run_pub PUBLISH=false
expect "dry run succeeds" 0 $?
expect "dry run creates no release" 0 "$(find "$GH_STATE/releases" -mindepth 1 | wc -l)"
expect "dry run writes signed repo-out" 0 "$(repo_valid_sig "$work/repo-out/repodata"; echo $?)"
expect "dry run includes packages dir" 1 "$(ls "$work/repo-out/packages" | wc -l)"

# 2. First publish creates both releases with --latest=false and uploads in safe order.
reset_state
SRC=$work/a
run_pub
expect "first publish succeeds" 0 $?
expect "first publish lists package with packages/ href" \
  "one 1-1.fc45 packages/one-1-1.fc45.x86_64.rpm" "$(listed "$meta_dir/assets")"
expect "first publish creates releases with --latest=false" 2 "$(grep -c -- '--latest=false' "$GH_STATE/creates.log")"
last3=$(tail -n 3 "$GH_STATE/uploads.log" | paste -sd,)
expect "upload order ends with index-rpm.gpg, repomd.xml.asc, repomd.xml" \
  "rpm/fedora-45/repodata index-rpm.gpg,rpm/fedora-45/repodata repomd.xml.asc,rpm/fedora-45/repodata repomd.xml" "$last3"
expect "first upload is rpm package" \
  "rpm/fedora-45/packages one-1-1.fc45.x86_64.rpm" "$(head -n 1 "$GH_STATE/uploads.log")"
expect "lock cleaned up after publish" 0 "$(find "$GH_STATE/refs" -mindepth 1 | wc -l)"

# 3. Second publish merges and keeps recent (<1h) old metadata files.
old_primary=$(ls "$meta_dir/assets"/*-primary.xml.gz | head -n 1)
old_primary_name=$(basename "$old_primary")
SRC=$work/b
run_pub
expect "second publish succeeds" 0 $?
expect "second publish merges into existing index" \
  "one 1-1.fc45 packages/one-1-1.fc45.x86_64.rpm,two 1-1.fc45 packages/two-1-1.fc45.x86_64.rpm" \
  "$(listed "$meta_dir/assets")"
expect "recent old metadata (<1h) is kept" 0 "$(test -f "$old_primary"; echo $?)"

cp -r "$GH_STATE" "$work/good_second"

# 4. Old metadata and unreferenced RPM older than 1 hour are pruned after readback.
old_ts=$(date -u -d '2 hours ago' +%Y-%m-%dT%H:%M:%SZ)
printf '%s\n' "$old_ts" > "$meta_dir/meta/$old_primary_name.ts"
SRC=$work/d; run_pub
SRC=$work/e; run_pub
printf '%s\n' "$old_ts" > "$pkg_dir/meta/one-1-1.fc45.x86_64.rpm.ts"
SRC=$work/f; run_pub
expect "prune publish succeeds" 0 $?
expect "old metadata (>1h) is deleted after readback" 1 "$(test -f "$old_primary"; echo $?)"
expect "unreferenced rpm (>1h, older than 3 versions) is deleted" 1 "$(test -f "$pkg_dir/assets/one-1-1.fc45.x86_64.rpm"; echo $?)"
expect "newest 3 versions of one stay" \
  "one 2-1.fc45 packages/one-2-1.fc45.x86_64.rpm,one 3-1.fc45 packages/one-3-1.fc45.x86_64.rpm,one 4-1.fc45 packages/one-4-1.fc45.x86_64.rpm,two 1-1.fc45 packages/two-1-1.fc45.x86_64.rpm" \
  "$(listed "$meta_dir/assets")"

# 5. Downgrade is refused without touching remote state.
before=$(find "$GH_STATE/releases" -type f -path '*/assets/*' | sort | xargs sha256sum)
SRC=$work/down
run_pub
expect "downgrade is refused" 1 $?
grep -q "older than published" "$work/log"
expect "downgrade explains why" 0 $?
after=$(find "$GH_STATE/releases" -type f -path '*/assets/*' | sort | xargs sha256sum)
expect "downgrade leaves remote unchanged" "$before" "$after"

# 6. Unmet dependency is refused without touching remote state.
SRC=$work/baddep
run_pub
expect "unmet dependency is refused" 1 $?
grep -q "unmet dependencies" "$work/log"
expect "unmet dependency explains why" 0 $?
after=$(find "$GH_STATE/releases" -type f -path '*/assets/*' | sort | xargs sha256sum)
expect "unmet dependency leaves remote unchanged" "$before" "$after"

# 7. Asset names GitHub changes (~, ^, +, :) are refused before uploading.
for ch in '~' '^' '+' ':'; do
  bad_dir=$work/bad-$RANDOM
  mkdir -p "$bad_dir"
  printf 'name=bad\nver=1\nrel=1\narch=x86_64\nepoch=0\n' > "$bad_dir/bad-1${ch}git-1.x86_64.rpm"
  reset_state
  SRC=$bad_dir
  run_pub
  expect "asset name containing '$ch' is refused" 1 $?
  expect "no release created for '$ch'" 0 "$(find "$GH_STATE/releases" -mindepth 1 | wc -l)"
done

# 8. Crash between every pair of upload steps on FIRST publish.
# Uploads: 0=pkg, 1=primary, 2=filelists, 3=other, 4=index-rpm.gpg, 5=repomd.xml.asc, 6=repomd.xml.
for ((n = 0; n <= 6; n++)); do
  reset_state
  echo 0 > "$GH_STATE/sent"
  SRC=$work/a
  run_pub FAIL_AT_UPLOAD=$n
  expect "first publish cut off at upload $n fails" 1 $?
  SRC=$work/a
  run_pub
  expect "next publish repairs first publish cut off at upload $n" \
    "0 one 1-1.fc45 packages/one-1-1.fc45.x86_64.rpm" "$? $(listed "$meta_dir/assets")"
  expect "repaired first publish at $n has valid signature" 0 "$(repo_valid_sig "$meta_dir/assets"; echo $?)"
done

# 9. Crash between every pair of upload steps on SECOND publish.
for ((n = 0; n <= 6; n++)); do
  rm -rf "$GH_STATE" && cp -r "$work/good_second" "$GH_STATE"
  echo 0 > "$GH_STATE/sent"
  SRC=$work/c
  run_pub FAIL_AT_UPLOAD=$n
  expect "second publish cut off at upload $n fails" 1 $?
  if ((n != 6)); then
    # Only the gap between repomd.xml.asc (upload 5) and repomd.xml (upload 6) mismatches the signature.
    expect "repo stays signed during crash at upload $n" 0 "$(repo_valid_sig "$meta_dir/assets"; echo $?)"
  else
    expect "crash between repomd.xml.asc and repomd.xml fails closed" 1 "$(repo_valid_sig "$meta_dir/assets"; echo $?)"
  fi
  SRC=$work/c
  run_pub
  expect "next publish repairs second publish cut off at upload $n" \
    "0 one 1-1.fc45 packages/one-1-1.fc45.x86_64.rpm,three 1-1.fc45 packages/three-1-1.fc45.x86_64.rpm,two 1-1.fc45 packages/two-1-1.fc45.x86_64.rpm" \
    "$? $(listed "$meta_dir/assets")"
  expect "repaired second publish at $n has valid signature" 0 "$(repo_valid_sig "$meta_dir/assets"; echo $?)"
done

# 10. Tampering checks: unsigned metadata with index-rpm.gpg recovers; without it or wrong key refuses.
rm -rf "$GH_STATE" && cp -r "$work/good_second" "$GH_STATE"
mkdir -p "$work/tamper/packages"
cp "$work/planted"/*.rpm "$work/tamper/packages/"
"$work/bin/createrepo_c" --unique-md-filenames --no-database "$work/tamper"
cp "$work/tamper/repodata"/* "$meta_dir/assets/"
cp -r "$GH_STATE" "$work/bad_state"
SRC=$work/c
run_pub
expect "tampered index recovers from index-rpm.gpg" \
  "0 one 1-1.fc45 packages/one-1-1.fc45.x86_64.rpm,three 1-1.fc45 packages/three-1-1.fc45.x86_64.rpm,two 1-1.fc45 packages/two-1-1.fc45.x86_64.rpm" \
  "$? $(listed "$meta_dir/assets")"
grep -q '::warning::rpm-repo-publish: published repodata' "$work/log"
expect "tampered recovery emits warning" 0 $?

rm -rf "$GH_STATE" && cp -r "$work/bad_state" "$GH_STATE"
rm -f "$meta_dir/assets/index-rpm.gpg"
before=$(find "$GH_STATE/releases" -type f -path '*/assets/*' | sort | xargs sha256sum)
SRC=$work/c
run_pub
expect "unsigned index without index-rpm.gpg is refused" 1 $?
after=$(find "$GH_STATE/releases" -type f -path '*/assets/*' | sort | xargs sha256sum)
expect "unsigned index leaves remote unchanged" "$before" "$after"

theirs=$work/theirs
mkdir -m 700 "$theirs"
gpg --homedir "$theirs" --batch --quiet --import <<< "$other"
gpg --homedir "$theirs" --batch --yes --armor --detach-sign -o "$meta_dir/assets/repomd.xml.asc" "$meta_dir/assets/repomd.xml"
gpg --batch --quiet --import <<< "$(gpg --homedir "$theirs" --armor --export)"
SRC=$work/c
run_pub
expect "index signed by another key is refused" 1 $?

# 11. Two runs at once serialize via publish-lock and keep both packages.
rm -rf "$GH_STATE" && cp -r "$work/good_second" "$GH_STATE"
mk_rpm "$work/p1" par-a 1
mk_rpm "$work/p2" par-b 1
hold_flag=$work/release_hold
rm -f "$hold_flag"
(cd "$work" && HOLD_LOCK_FILE=$hold_flag "$publish" fedora-45 "$work/p1") > "$work/log1" 2>&1 &
pid1=$!
for _ in $(seq 200); do
  [[ -f $GH_STATE/held_once ]] && break
  /usr/bin/sleep 0.02
done
(cd "$work" && "$publish" fedora-45 "$work/p2") > "$work/log2" 2>&1 &
pid2=$!
for _ in $(seq 200); do
  grep -q 'is held, waiting' "$work/log2" 2>/dev/null && break
  /usr/bin/sleep 0.02
done
grep -q 'is held, waiting' "$work/log2"
expect "second concurrent run waits on lock" 0 $?
: > "$hold_flag"
wait "$pid1"; r1=$?
wait "$pid2"; r2=$?
expect "both concurrent runs succeed" "0 0" "$r1 $r2"
expect "both concurrent packages are published" \
  "one 1-1.fc45 packages/one-1-1.fc45.x86_64.rpm,par-a 1-1.fc45 packages/par-a-1-1.fc45.x86_64.rpm,par-b 1-1.fc45 packages/par-b-1-1.fc45.x86_64.rpm,two 1-1.fc45 packages/two-1-1.fc45.x86_64.rpm" \
  "$(listed "$meta_dir/assets")"
expect "lock cleaned up after concurrent runs" 0 "$(find "$GH_STATE/refs" -mindepth 1 | wc -l)"

exit "$fail"
