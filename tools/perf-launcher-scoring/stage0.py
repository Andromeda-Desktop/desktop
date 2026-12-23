#!/usr/bin/env python3
"""Stage 0 only: configure and dry-inspect the exact published scoring review.

No product build or test execution. No shell/GUI launch, package installation,
download, existing build modification, or publication. Requires a dedicated
single-file harness child of the scoring commit. Run with Python -I -B.
"""
import argparse
import collections
import hashlib
import json
import os
from pathlib import Path
import re
import shlex
import shutil
import stat
import subprocess
import sys
import tempfile
import time

CANDIDATE = "d84689bd52a4aa7d3ae26ee14419038686334c19"
BASELINE = "d81952fb90e92a6d91a3ff974b1a21534673986a"
BASE_SOURCE = Path("/tmp/andromeda-audit-d81952fb.aDlGkt/src")
BASE_BUILD = BASE_SOURCE / "shell/build-audit"
BASE_PREFIX = BASE_SOURCE / "shell/build-audit-prefix"
HARNESS_REL = "tools/perf-launcher-scoring/stage0.py"
BLOB_LOCKS = {
    "libdesk-ui/src/util/fuzzy_match.cpp": "c3d894ae29fe14a548c2e0664e94f693696bd404",
    "shell/src/launcher/app_provider.cpp": "023991004ab08736d11731439cdcfbb2bdc09fd9",
    "shell/tests/app_provider_typo_test.cpp": "829f8420a3d71bced2576095121de9b517072db3",
    "shell/meson.build": "9067bc6762a1117f4f06c3f8303fb00461a42190",
    "shell/meson_options.txt": "153433967e569b713412a7194c37d5874a685d0c",
    "libdesk-ui/meson.build": "4a0d7861185288e6ce68d961ed1f8153a716154f",
    "libdesk-system/meson.build": "1b0f941536b9103674f383f2c430584e7f35b1f2",
    "shell/tests/search_broker_test.cpp": "8ad7d814902906399c9cf8228e7cbaa93e0b8c72",
    "shell/tests/search_ranker_test.cpp": "65a936ddf8bd68b3b3107b6d510e2d36f609afa8",
}
BASE_ARTIFACTS = {
    "andromeda-shell": "f2ef62ae51e49fe7b88716920517d7bccabc2e323cfbf1a5cf843ea2056d21b6",
    "andromeda-shell.so": "415d262d8df68a2f37f8e4858b19b1029f8484500b2e4160f33ed08d1132085e",
    "subprojects/libdesk-system/noctalia-calc.so": "291e212b176a2b2e1ae101709b8d8de67e2150a45623211b774ceb07b89f51cc",
}
PRODUCTION = ("libdesk-ui/src/util/fuzzy_match.cpp", "shell/src/launcher/app_provider.cpp")
TESTS = ("app_provider_typo", "search_broker", "search_ranker")
ARCHIVES = ("desk_ui", "desk_system", "noctalia_auth_ui", "noctalia_core", "noctalia_cold")
SOURCE_DIRS = ("shell", "libdesk-ui", "libdesk-system")
BASE_FILES = ("intro-buildoptions.json", "intro-compilers.json", "intro-dependencies.json")
MIN_FREE_BYTES = 3 * 1024**3
MIN_MEM_BYTES = 2 * 1024**3
DEADLINE = time.monotonic() + 15 * 60
META = None
SCRATCH = None


def require(ok, why):
    if not ok:
        raise RuntimeError(why)


def digest(path):
    h = hashlib.sha256()
    with path.open("rb") as f:
        for part in iter(lambda: f.read(1 << 20), b""):
            h.update(part)
    return h.hexdigest()


def local_tool(name):
    p = shutil.which(name)
    require(p is not None, "missing local tool: " + name)
    p = Path(p)
    require(p.is_absolute() and p.resolve(strict=True).is_file(), "invalid tool: " + name)
    return str(p)


def execute(args, *, cwd=None, limit=30, log=None, env=None):
    """Capture exact ordinary local command; never launch app or test."""
    remaining = int(DEADLINE - time.monotonic())
    require(remaining > limit + 35, "stage0 time reserve exhausted")
    if log is not None or Path(str(args[0])).name != "git":
        print("STEP", shlex.join(map(str, args)), flush=True)
    cmd = [local_tool("timeout"), "--signal=TERM", "--kill-after=30s", str(limit), *map(str, args)]
    # Shell never involved. GNU timeout and Hub's enclosing per-run scope bound
    # config/dry tools. No nested systemd scope, service or machine change.
    if log is None:
        out = subprocess.run(cmd, cwd=cwd, env=env, stdout=subprocess.PIPE,
                             stderr=subprocess.PIPE, check=False, timeout=limit+33)
        if out.returncode:
            # Report no raw dependency paths/log/env to chat; private metadata
            # retained when log passed. Only bounded first diagnostic line.
            summary = out.stderr.decode(errors="replace").splitlines()[:1]
            raise RuntimeError(f"command failed ({out.returncode}): {args[0]} {summary}")
        return out.stdout
    with log.open("xb") as f:
        out = subprocess.run(cmd, cwd=cwd, env=env, stdout=f, stderr=subprocess.STDOUT,
                             check=False, timeout=limit+33)
    require(out.returncode == 0, f"command failed ({out.returncode}); private log {log.name}")
    return b""


def git(root, *args, limit=30):
    # No network operation or new credentials.
    return execute([local_tool("git"), "-C", root, *args], limit=limit)


def one_line(blob):
    return blob.decode("utf-8").strip()


def baseline_state():
    require(BASE_SOURCE.resolve(strict=True) == BASE_SOURCE, "baseline source path changed")
    require(BASE_BUILD.resolve(strict=True) == BASE_BUILD, "baseline build path changed")
    require(one_line(git(BASE_SOURCE, "rev-parse", "HEAD")) == BASELINE, "wrong baseline pin")
    require(not git(BASE_SOURCE, "status", "--porcelain", "--untracked-files=no", "--", *SOURCE_DIRS),
            "baseline tracked shell input dirty")
    actual = {}
    for name, expected in BASE_ARTIFACTS.items():
        p = BASE_BUILD / name
        require(p.resolve(strict=True).is_relative_to(BASE_BUILD) and p.is_file(), "bad baseline artifact")
        actual[name] = digest(p)
        require(actual[name] == expected, "baseline artifact changed: " + name)
    # Detect accidental writes to generated metadata used for comparison.
    for name in BASE_FILES:
        p = BASE_BUILD / "meson-info" / name
        require(p.is_file() and p.resolve(strict=True).is_relative_to(BASE_BUILD),
                "missing baseline metadata: " + name)
        actual["meson-info/" + name] = digest(p)
    for name in ("lazy-sonames.txt", "compile_commands.json", "build.ninja"):
        p = BASE_BUILD / name
        require(p.is_file() and p.resolve(strict=True).is_relative_to(BASE_BUILD),
                "missing baseline input " + name)
        actual[name] = digest(p)
    return actual


def capacity(parent):
    d = shutil.disk_usage(parent)
    with Path("/proc/meminfo").open() as f:
        vals = {key: int(value) for key, value in re.findall(r"^(MemAvailable|MemTotal):\s+(\d+)\s+kB$", f.read(), re.M)}
    require("MemAvailable" in vals and "MemTotal" in vals, "cannot measure actual MemAvailable")
    info = {"scratch_parent": str(parent), "free_bytes": d.free, "total_bytes": d.total,
            "mem_available_bytes": vals["MemAvailable"] * 1024,
            "mem_total_bytes": vals["MemTotal"] * 1024}
    print("CAPACITY", json.dumps(info, sort_keys=True), flush=True)
    require(d.free >= MIN_FREE_BYTES, "less than 3 GiB free on selected scratch filesystem")
    require(info["mem_available_bytes"] >= MIN_MEM_BYTES, "less than 2 GiB MemAvailable")
    return info


def source_state(root):
    require(root.resolve(strict=True) == root, "candidate source not canonical")
    require(one_line(git(root, "rev-parse", "HEAD")) == CANDIDATE, "not original scoring pin")
    # Symbolic ref must be absent. Rev-parse --abbrev-ref reports HEAD when detached.
    require(one_line(git(root, "rev-parse", "--abbrev-ref", "HEAD")) == "HEAD", "not detached")
    require(not git(root, "status", "--porcelain", "--untracked-files=no", "--", *SOURCE_DIRS),
            "candidate tracked inputs dirty")
    for rel, expected in BLOB_LOCKS.items():
        p = root / rel
        require(p.resolve(strict=True) == p and p.is_file(), "unexpected source file alias " + rel)
        require(one_line(git(root, "rev-parse", "HEAD:" + rel)) == expected, "wrong committed source " + rel)
        require(one_line(git(root, "hash-object", "--no-filters", p)) == expected, "wrong working source " + rel)


def aliases(root):
    """Check true symlink entries by git index, raw bytes, canonical in-tree target."""
    rows = git(root, "ls-files", "--stage", "-z", "--", *SOURCE_DIRS).split(b"\0")
    links = {}
    for row in rows:
        if not row:
            continue
        rawmeta, rawpath = row.split(b"\t", 1)
        mode, blob, stage = rawmeta.split()
        require(stage == b"0", "unmerged scoped entry")
        if mode != b"120000":
            continue
        rel = os.fsdecode(rawpath)
        p = root / rel
        require(p.is_symlink(), "missing tracked symlink " + rel)
        target = os.readlink(p)
        require(os.fsencode(target) == git(root, "cat-file", "blob", blob.decode()),
                "changed raw symlink bytes " + rel)
        lex = Path(os.path.normpath(p.parent / target))
        require(lex.is_relative_to(root), "symlink lexical target outside own tree " + rel)
        links[rel] = (blob.decode(), target)
    checked = {}
    for rel, (blob, target) in links.items():
        q = (root / rel).resolve(strict=True)
        require(q.is_relative_to(root), "symlink canonical target outside own tree " + rel)
        dest = q.relative_to(root).as_posix()
        require(bool(git(root, "--literal-pathspecs", "ls-files", "-z", "--", dest)),
                "symlink target not tracked " + rel)
        checked[rel] = (blob, target, dest)
    for name in ("libdesk-ui", "libdesk-system"):
        rel = "shell/subprojects/" + name
        p, direct = root / rel, root / name
        require(rel in checked and p.resolve(strict=True) == direct,
                "expected canonical subproject alias missing: " + rel)
        require(direct.resolve(strict=True) == direct and (direct / "meson.build").is_file(),
                "subproject source root mismatch " + name)
    assets = root / "shell/subprojects/libdesk-ui/assets"
    require(assets.resolve(strict=True) == root / "libdesk-ui/assets", "assets canonical source mismatch")
    for rel in ("emoji.json", "fonts/noctalia-tabler.ttf", "translations/en.json"):
        p = assets / rel
        require(p.resolve(strict=True) == root / "libdesk-ui/assets" / rel and p.is_file(),
                "asset location mismatch " + rel)
    return checked


def read_json(path):
    with path.open() as f:
        return json.load(f)


def save_json(path, data):
    with path.open("x") as f:
        json.dump(data, f, indent=2, sort_keys=True)
        f.write("\n")


def normalize(data, root, build, prefix):
    # Crucial: actual historical prefix ".../build-audit-prefix" begins with
    # ".../build-audit". Match longest root FIRST. Boundary avoids subword hits.
    pairs = sorted(((str(root), "@SRC@"), (str(build), "@BUILD@"), (str(prefix), "@PREFIX@")),
                   key=lambda row: len(row[0]), reverse=True)
    def go(x):
        if isinstance(x, str):
            for a,b in pairs:
                x = re.sub(re.escape(a) + r"(?=$|[/\s:'\";,)\]])", lambda _: b, x)
            return x
        if isinstance(x, list):
            return [go(v) for v in x]
        if isinstance(x, dict):
            return {k:go(v) for k,v in x.items()}
        return x
    return go(data)


def options(rows):
    result = {}
    for row in rows:
        key = (row["section"], row["name"])
        require(key not in result, "ambiguous Meson option " + repr(key))
        result[key] = row["value"]
    return result


def dep_counter(rows):
    keys = ("name","type","version","compile_args","link_args","include_directories","sources","extra_files")
    return collections.Counter(json.dumps({k:r.get(k) for k in keys}, sort_keys=True) for r in rows)


def compile_rows(root, build, names):
    result = {}
    expected = {Path(r).name: root/r for r in names}
    for row in read_json(build / "compile_commands.json"):
        directory = Path(row["directory"]).resolve(strict=True)
        p = Path(row["file"])
        if p.name not in expected:
            continue
        require(directory.is_relative_to(build), "compile command from wrong directory")
        if not p.is_absolute():
            p = directory/p
        resolved = p.resolve(strict=True)
        require(resolved == expected[p.name], "compile command resolves outside exact source " + str(p))
        require(p.name not in result, "duplicate intended source compilation " + p.name)
        require(isinstance(row.get("command"), str) or isinstance(row.get("arguments"), list),
                "unknown compile command format")
        result[p.name] = row
    require(set(result)==set(expected), "missing exact source compiler command")
    return result


def metadata(root, build, prefix, meta):
    old_info = BASE_BUILD / "meson-info"
    new_info = build / "meson-info"
    def old(name):
        return normalize(read_json(old_info / name), BASE_SOURCE,BASE_BUILD,BASE_PREFIX)
    def new(name):
        return normalize(read_json(new_info / name),root,build,prefix)
    a,c = options(old("intro-buildoptions.json")), options(new("intro-buildoptions.json"))
    diff = {str(k):[a.get(k),c.get(k)] for k in a.keys()|c.keys() if a.get(k)!=c.get(k)}
    save_json(meta/"option-diff.json",diff)
    changed = [(k,a.get(k),c.get(k)) for k in a.keys()|c.keys() if a.get(k)!=c.get(k)]
    require(len(changed)==1 and changed[0][0][1]=="tests" and changed[0][1:]==("disabled","enabled"),
            "build options differ beyond tests and normalized private prefix")
    require(old("intro-compilers.json")==new("intro-compilers.json"),"historical compiler/linker metadata differs")
    # Record exact selected dependency resolution fields (not merely versions).
    base, cand = dep_counter(old("intro-dependencies.json")), dep_counter(new("intro-dependencies.json"))
    removed,added = base-cand,cand-base
    save_json(meta/"dependency-diff.json",{"removed":dict(removed),"added":dict(added)})
    require(not removed, "baseline dependencies changed/removed")
    require(all(json.loads(k)["name"]=="wayland-server" for k in added),
            "unexpected non-test dependency added")
    require((BASE_BUILD/"lazy-sonames.txt").read_bytes()==(build/"lazy-sonames.txt").read_bytes(),
            "lazy SONAME resolution differs")
    wanted = (*PRODUCTION, *("shell/tests/"+name+"_test.cpp" for name in TESTS))
    oldrows=compile_rows(BASE_SOURCE,BASE_BUILD,PRODUCTION)
    rows=compile_rows(root,build,wanted)
    # Compare actual production compile command tokens, not just option flags.
    def args(row):
        return row["arguments"] if "arguments" in row else shlex.split(row["command"])
    def normargs(row, r, b, p):
        return normalize(args(row),r,b,p)
    for name, row in oldrows.items():
        require(normargs(row,BASE_SOURCE,BASE_BUILD,BASE_PREFIX)==normargs(rows[name],root,build,prefix),
                "production compiler flags/command differ for " + name)
    for test in TESTS:
        tokens = args(rows[test+"_test.cpp"])
        require("-DNDEBUG" not in tokens, "test assertions disabled")
        require(any(x.startswith("-std=c++23") for x in tokens), "C++23 not used by test")
    save_json(meta/"selected-compile-rows.json",rows)
    return {"options":"test flag only", "compilers":"exact metadata parity",
            "dependency_entries_baseline":sum(base.values()),"test_only_additions":sum(added.values()),
            "lazy_sonames":"exact", "production_compile_tokens":len(oldrows), "exact_compile_sources":len(rows)}


def graphs(build, meta, env):
    tests=read_json(build/"meson-info/intro-tests.json")
    targets=read_json(build/"meson-info/intro-targets.json")
    wanted=(*ARCHIVES,*(name+"_test" for name in TESTS))
    found={}
    for t in targets:
        if t["name"] not in wanted:
            continue
        require(t["name"] not in found,"ambiguous target "+t["name"])
        names=t["filename"] if isinstance(t["filename"],list) else [t["filename"]]
        require(len(names)==1,"unexpected output count "+t["name"])
        p=Path(names[0])
        if not p.is_absolute():
            p=build/p
        # Target output may not yet exist. Resolve its existing parents.
        p=p.resolve(strict=False)
        require(p.is_relative_to(build),"wrong output location "+t["name"])
        found[t["name"]]=p.relative_to(build).as_posix()
    require(set(wanted)==set(found),"missing named target")
    require(set(TESTS)<={t["name"] for t in tests},"missing selected Meson tests")
    ninja=local_tool("ninja")
    result=execute([ninja,"-C",build,"-t","targets","all"],limit=30,env=env)
    (meta/"ninja-targets.txt").write_bytes(result)
    actual={line.rsplit(": ",1)[0] for line in result.decode(errors="strict").splitlines() if ": " in line}
    require("generated-headers" in actual,"missing generated-headers alias")
    require(set(found.values())<=actual,"introspected target paths not in Ninja graph")
    # Ninja -n prints only; -t commands prints command graph without executing.
    # One stage per future serial request; no real object, app or test invocation.
    groups={"A":["generated-headers",*(found[n] for n in ARCHIVES[:3])],
            "B":[found["noctalia_core"]],"C":[found["noctalia_cold"]],
            **{"D"+str(i+1):[found[n+"_test"]] for i,n in enumerate(TESTS)}}
    counts={}
    for name, outputs in groups.items():
        dry=meta/(name+"-dry.txt"); commands=meta/(name+"-commands.txt")
        execute([ninja,"-C",build,"-n","-v",*outputs],limit=40,log=dry,env=env)
        execute([ninja,"-C",build,"-t","commands",*outputs],limit=40,log=commands,env=env)
        for p in (dry,commands):
            data=p.read_bytes()
            require(str(BASE_SOURCE).encode() not in data,"graph references old baseline source/build")
            # No known download/installer commands permitted in selected graph.
            require(not re.search(rb"(?:^|&&|;|\|\|)\s*(?:[0-9]+/\s*)?(?:\[[0-9]+/[0-9]+\]\s*)?(?:/[\w./+-]+/)?(?:curl|wget|pacman|apt-get|meson\s+install|ninja\s+install)(?=\s|$)",data,re.M),
                    "unexpected download/install command in graph "+p.name)
        counts[name]={"targets":outputs,"dry_lines":len(dry.read_bytes().splitlines()),
                      "command_lines":len(commands.read_bytes().splitlines())}
    save_json(meta/"target-plan.json",{"targets":found,"groups":counts})
    # No expected production or test outputs may have been built in stage0.
    require(all(not (build/p).exists() for p in found.values()),"unexpected compiled selected target output at stage0")
    return counts


def harness_root():
    own=Path(__file__).resolve(strict=True)
    cwd=Path.cwd().resolve(strict=True)
    root=Path(one_line(git(cwd,"rev-parse","--show-toplevel"))).resolve(strict=True)
    require(own==root/HARNESS_REL,"script not in expected harness checkout location")
    head=one_line(git(root,"rev-parse","HEAD"))
    parents=one_line(git(root,"rev-list","--parents","-n","1",head)).split()
    require(parents==[head,CANDIDATE],"harness HEAD is not exact single child of scoring candidate")
    d=git(root,"diff-tree","--no-commit-id","--name-status","-r","-z",CANDIDATE,head)
    require(d==b"A\0"+HARNESS_REL.encode()+b"\0","harness child added more than exact script")
    require(not git(root,"status","--porcelain","--untracked-files=no"),"harness tracked checkout dirty")
    require(one_line(git(root,"hash-object","--no-filters",own))==one_line(git(root,"rev-parse","HEAD:"+HARNESS_REL)),
            "harness script working bytes differ from published child")
    return root,head


def main():
    global META,SCRATCH
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--scratch-parent",type=Path,required=True,help="existing private HOME/audit, no symlinks")
    args=parser.parse_args()
    require(sys.flags.isolated and sys.dont_write_bytecode,"run with python3 -I -B")
    require(os.getuid()!=0,"ordinary non-root runner required")
    home=Path(os.environ["HOME"]).resolve(strict=True)
    parent=args.scratch_parent
    require(parent.is_absolute() and parent==home/"audit" and parent.resolve(strict=True)==parent,
            "scratch parent must be canonical existing HOME/audit")
    st=parent.stat(follow_symlinks=False)
    require(stat.S_ISDIR(st.st_mode) and st.st_uid==os.getuid() and stat.S_IMODE(st.st_mode)==0o700,
            "scratch parent must be private owned mode 700 directory")
    for name in ("git","meson","ninja","timeout"):
        local_tool(name)
    os.umask(0o077)
    harness,head=harness_root()
    before=baseline_state()
    info=capacity(parent) # no new worktree, config or build before exact threshold
    scratch=Path(tempfile.mkdtemp(prefix="andromeda-score-d84689bd.",dir=parent))
    SCRATCH=scratch
    require(scratch.resolve(strict=True)==scratch and scratch.stat().st_uid==os.getuid() and stat.S_IMODE(scratch.stat().st_mode)==0o700,
            "private scratch ownership changed")
    print("SCORE_PRIVATE_ROOT",scratch,flush=True)
    meta=scratch/"meta"; meta.mkdir(mode=0o700); META=meta
    root=scratch/"src"; build=root/"shell/build-score"; prefix=scratch/"unused-prefix"
    # Detached original candidate, not harness child. Git metadata registers
    # worktree; existing branch/index/build remains unchanged.
    checkout_env=dict(os.environ); checkout_env.update(GIT_NO_LAZY_FETCH="1",GIT_TERMINAL_PROMPT="0",GIT_LFS_SKIP_SMUDGE="1")
    execute([local_tool("git"),"-C",harness,"-c","submodule.recurse=false","worktree","add","--detach",root,CANDIDATE],
            limit=120,log=meta/"worktree.log",env=checkout_env)
    source_state(root)
    checked=aliases(root); require(checked==aliases(BASE_SOURCE),"tracked source aliases differ")
    save_json(meta/"aliases.json",checked)
    for rel in ("emoji.json","fonts/noctalia-tabler.ttf","translations/en.json"):
        a=Path("libdesk-ui/assets")/rel
        require(digest(root/a)==digest(BASE_SOURCE/a),"baseline/candidate asset input bytes differ: "+rel)
    require(not build.exists() and not prefix.exists(),"new private build output already exists")
    capacity(parent) # exact post-checkout free bytes, before config
    env=dict(os.environ); env.update(CI="1",CARGO_BUILD_JOBS="2",CARGO_NET_OFFLINE="true")
    versions={}
    for name in ("meson","ninja"):
        versions[name]=one_line(execute([local_tool(name),"--version"],env=env))
    save_json(meta/"tool-versions.json",versions)
    execute([local_tool("meson"),"setup","build-score","--buildtype=release",
             "-Dcpp_std=c++23","-Dtests=enabled","-Db_lto=true","-Db_lto_threads=2",
             "-Dbackend_max_links=1","-Dnative_optimizations=false","-Dlibdesk-ui:dev_tokens=false",
             "--prefix",prefix,"--wrap-mode=nodownload"],
            cwd=root/"shell",limit=480,log=meta/"meson-setup.log",env=env)
    require((build/"build.ninja").is_file(),"missing configured Ninja graph")
    for name in (*BASE_FILES,"intro-targets.json","intro-tests.json"):
        p=build/"meson-info"/name
        require(p.is_file() and p.resolve(strict=True).is_relative_to(build),"missing candidate metadata "+name)
        shutil.copyfile(p,meta/name)
    m=metadata(root,build,prefix,meta)
    g=graphs(build,meta,env)
    source_state(root)
    require(before==baseline_state(),"baseline artifact or comparison metadata changed")
    result={"status":"STAGE0_CONFIG_DRY_ONLY_OK","candidate":CANDIDATE,"harness":head,
            "baseline":BASELINE,"scratch":str(scratch),"capacity":info,"tool_versions":versions,
            "baseline_hashes":before,"aliases":len(checked),"metadata":m,"graph_groups":g}
    save_json(meta/"receipt.json",result)
    print(json.dumps(result,sort_keys=True),flush=True)


if __name__=="__main__":
    try:
        main()
    except Exception as exc:
        print("HOLD_STAGE0",type(exc).__name__,str(exc)[:500],flush=True)
        if META is not None:
            save_json(META/"hold.json",{"status":"HOLD_STAGE0","error_type":type(exc).__name__,
                                        "reason":str(exc)[:2000],"scratch":str(SCRATCH)})
        raise SystemExit(1)
