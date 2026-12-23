#!/usr/bin/env python3
"""Prepare one pinned scroll test worktree and inspect build graph. No build/test."""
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

BASE = "d81952fb90e92a6d91a3ff974b1a21534673986a"
CAND = "e4f231c814fb2269efcccc7ff4268edc488e5e6b"
HELPER = "tools/perf-scroll-native/stage1.py"
BASE_ROOT = Path("/tmp/andromeda-audit-d81952fb.aDlGkt/src")
TARGET = "tests/scrolling-layout-test"
MIN_FREE = 3 * 1024**3
MIN_MEM_KIB = 2 * 1024**2
TIMEOUT_META = 35
TIMEOUT_SETUP = 900
MAX_CAPTURE = 40_000_000
ROOTS = (("subprojects", "wlroots"), ("subprojects", "libliftoff"))
BINARIES = {
    "compositor/build-baseline-patched/andromeda":
        "9c123f39830cf614a53d0740a0e745218db4c772d56624b6b17d3d330d2e6539",
    "shell/build-audit/andromeda-shell":
        "f2ef62ae51e49fe7b88716920517d7bccabc2e323cfbf1a5cf843ea2056d21b6",
    "shell/build-audit/andromeda-shell.so":
        "415d262d8df68a2f37f8e4858b19b1029f8484500b2e4160f33ed08d1132085e",
    "shell/build-audit/subprojects/libdesk-system/noctalia-calc.so":
        "291e212b176a2b2e1ae101709b8d8de67e2150a45623211b774ceb07b89f51cc",
}
# Prior receipts checked the graph hashes before/after but did not publish values.
BASE_GRAPH = (
    "compositor/build-baseline-patched/build.ninja",
    "compositor/build-baseline-patched/meson-private/coredata.dat",
    "shell/build-audit/build.ninja",
    "shell/build-audit/meson-private/coredata.dat",
)
SCROLL_FILES = {
    "compositor/src/layout/scrolling.cpp": (
        "2ca71d055b6c50c94547ab1fa394ebdc08925302", "6972bed01e728f394c5836e42e016816f9eff3a3"),
    "compositor/src/layout/scrolling.h": (
        "46d25ab3d60a54b54efb096fcf16d3d9ea86b76e", "95514515373d72fe87edebaeff16f34042a0db9c"),
    "compositor/tests/unit/scrolling_layout.cpp": (
        "0258fee4fae8553d0e80364e256a1a1cbf97a665", "f38b0bb7764402156ce3fa32988389d1b53e2c2e"),
}
WRAPS = {
    "compositor/subprojects/wlroots.wrap": "8ed9d03a94c17d22e873f86c45e577b755dd5295",
    "compositor/subprojects/libliftoff.wrap": "bdc65d4c48dd818374f81a3a197e9750b2c0fe8a",
}
PATCHES = {
    "wlroots-cursor-plane-unchanged.patch": "98f20811afdbc2f34f2689dba95dd634445b1d7e",
    "wlroots-feedback-unregistered-plane.patch": "8b242e4ae596f3b9cd06f6a24e39745861e2734a",
    "wlroots-register-planes-without-modeset.patch": "f25890044244e42b122b531a2c1a17ae58f42d77",
    "wlroots-libliftoff-clear-in-fence.patch": "738f4bf6e97514c65d41ef8f617f57c90268dfc0",
    "wlroots-libliftoff-test-unshown-layer.patch": "ce9f11c4a53cef152bde05262863c75b3cc86767",
    "wlroots-session-close-removed-device.patch": "6d61c94701daf3c6aba9dd497f925ac63ac1b0f8",
    "wlroots-keep-previous-master-mode-blob.patch": "022dfae6ed80c432a3f407be01282154d7bb0789",
    "wlroots-mode-change-without-modeset.patch": "e2ed6e432ea430998106378027006793f38b795e",
    "wlroots-dmabuf-feedback-unchanged.patch": "cccd56dcbae533847862c25e174e6f85c602a85e",
    "wlroots-merge-queued-commits.patch": "e66c80823fa77fac18bfbf5c65c577eb98a8754d",
    "wlroots-nonblocking-modeset.patch": "1690985d025c575410fb17e8cba8a61bb1f11785",
    "wlroots-deferred-capture.patch": "da467a5e3e510c39e41ba3b980825c35a69dc3ab",
    "wlroots-libinput-staged-start.patch": "a7acac8f9fe0c997151c671bef00970553330361",
    "wlroots-dmabuf-reject-details.patch": "8fbae0963cc9eda1bffa33b8e906f21d1b7a64e5",
    "wlroots-edp-bad-link-keep-output.patch": "ebe2f4551ca3e2d9d6d837dff3ecb09d6af30271",
    "wlroots-data-control-filter.patch": "4c2968b50d75efc9476af53532174e4f484b6242",
    "libliftoff-skip-unchanged-planes.patch": "81c424770ab2670bb6352282588e23a2b7ba27fe",
    "libliftoff-realloc-without-plane.patch": "6e2fd9c0a1d2e4a76925e92adab5bca8318ce5ac",
    "libliftoff-reuse-without-test.patch": "612d9f40528759fd17700aa74e2df1ab94cc5f4c"
}
COMMON_FILES = {**WRAPS, **{"compositor/subprojects/packagefiles/" + k: v for k, v in PATCHES.items()}}
ALIAS = "compositor/protocols/dsk-surface-v1.xml"
ALIAS_TEXT = "../../protocol/dsk-surface-v1.xml"
ALIAS_BLOB = "bd8d868208dce198c5e3215fe659710887713e32"
CANON = "protocol/dsk-surface-v1.xml"
CANON_BLOB = "5f4e148af88b47c7a1fe49a89ca1ed053c7b2b6b"

def require(ok, why):
    if not ok:
        raise RuntimeError(why)

def emit(event, **fields):
    print(json.dumps({"event": event, **fields}, sort_keys=True, ensure_ascii=True), flush=True)

def raw_json(value):
    return json.dumps(value, sort_keys=True, ensure_ascii=True, separators=(",", ":")).encode()

def digest(data):
    return hashlib.sha256(data).hexdigest()

def strict_dir(p):
    p = Path(p)
    require(p.is_absolute() and p.resolve(strict=True) == p and
            stat.S_ISDIR(p.lstat().st_mode) and not p.is_symlink(), "not canonical real dir: " + str(p))
    return p

def ident(st):
    return st.st_dev, st.st_ino, st.st_size, st.st_mtime_ns, st.st_mode

def fingerprint_file(path, git_blob=False):
    path = Path(path)
    st = path.lstat()
    require(stat.S_ISREG(st.st_mode) and not path.is_symlink(), "not regular file: " + str(path))
    fd = os.open(path, os.O_RDONLY | os.O_CLOEXEC | os.O_NOFOLLOW)
    with os.fdopen(fd, "rb") as f:
        fst = os.fstat(f.fileno())
        require(ident(st) == ident(fst), "file changed before hash: " + str(path))
        h = hashlib.sha1() if git_blob else hashlib.sha256()
        if git_blob:
            h.update(("blob %d\0" % fst.st_size).encode("ascii"))
        while True:
            b = f.read(1 << 20)
            if not b:
                break
            h.update(b)
        require(ident(fst) == ident(os.fstat(f.fileno())), "file changed during hash: " + str(path))
    return h.hexdigest()

def git_blob_bytes(b):
    return hashlib.sha1(("blob %d\0" % len(b)).encode("ascii") + b).hexdigest()

def clean_env():
    env = os.environ.copy()
    for k in ("DISPLAY","WAYLAND_DISPLAY","WAYLAND_SOCKET","DBUS_SESSION_BUS_ADDRESS",
              "DBUS_SYSTEM_BUS_ADDRESS","NOTIFY_SOCKET","XDG_RUNTIME_DIR","XDG_CACHE_HOME"):
        env.pop(k,None)
    env.update(CI="1",CARGO_BUILD_JOBS="2",CARGO_NET_OFFLINE="true",CCACHE_DISABLE="1",GIT_TERMINAL_PROMPT="0")
    return env

def run(argv, cwd=None, env=None, timeout=TIMEOUT_META, cap=MAX_CAPTURE):
    # Never shell=True. Only known metadata/git/configure/dry-run commands.
    r = subprocess.run([os.fspath(x) for x in argv], cwd=cwd, env=clean_env() if env is None else env, stdin=subprocess.DEVNULL,
                       stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=timeout, check=False)
    require(len(r.stdout) <= cap and len(r.stderr) <= cap, "command exceeded bounded capture")
    if r.returncode:
        raise RuntimeError("command failed (%d): %s; stderr tail: %s" %
                           (r.returncode, os.fspath(argv[0]), r.stderr[-3000:].decode(errors="replace")))
    return r.stdout

def g(root, *argv):
    return run(["git", "-c", "core.hooksPath=/dev/null", "-C", root, *argv], cap=1_000_000)

def gt(root,*argv):
    return g(root,*argv).decode("ascii").strip()

def git_clean(root):
    g(root, "diff", "--quiet", "--no-ext-diff")
    g(root, "diff", "--quiet", "--cached", "--no-ext-diff")

def verify_regular_blob(root, ref, path, expected):
    require(gt(root, "rev-parse", ref + ":" + path) == expected, "tree object mismatch: " + path)
    f = root / path
    require(f.resolve(strict=True) == f, "unexpected regular-path alias: " + path)
    require(fingerprint_file(f, git_blob=True) == expected, "file blob mismatch: " + path)

def verify_alias(root, ref):
    tree = gt(root, "ls-tree", ref, "--", ALIAS)
    require(tree == "120000 blob " + ALIAS_BLOB + "\t" + ALIAS, "alias mode/blob mismatch")
    p = root / ALIAS
    require(p.is_symlink() and os.readlink(p) == ALIAS_TEXT, "alias link text mismatch")
    require(git_blob_bytes(os.fsencode(os.readlink(p))) == ALIAS_BLOB, "alias payload hash mismatch")
    target = root / CANON
    require(p.resolve(strict=True) == target and target.resolve(strict=True) == target, "canonical alias mismatch")
    verify_regular_blob(root, ref, CANON, CANON_BLOB)

def verify_source(root, ref, version):
    require(gt(root,"rev-parse","HEAD") == ref, "source HEAD mismatch")
    git_clean(root)
    for path, blob_pair in SCROLL_FILES.items():
        verify_regular_blob(root,ref,path,blob_pair[version])
    for path, blob in COMMON_FILES.items():
        verify_regular_blob(root,ref,path,blob)
    verify_alias(root,ref)

def baseline_snapshot():
    strict_dir(BASE_ROOT)
    verify_source(BASE_ROOT, BASE, 0)
    actual = {}
    for rel, expected in BINARIES.items():
        p = BASE_ROOT / rel
        require(p.resolve(strict=True) == p, "baseline binary alias: " + rel)
        actual[rel] = fingerprint_file(p)
        require(actual[rel] == expected, "baseline binary hash differs: " + rel)
    graph = {}
    for rel in BASE_GRAPH:
        p = BASE_ROOT / rel
        require(p.resolve(strict=True) == p, "baseline graph alias: " + rel)
        graph[rel] = fingerprint_file(p)
    return {"binary_sha256": actual, "graph_sha256": graph}

def manifest(root):
    strict_dir(root)
    strict_dir(root / "subprojects")
    entries = {("subprojects",): ("d", 0, None, None)}
    def walk(key, device):
        p = root.joinpath(*key)
        st = p.lstat()
        require(st.st_dev == device, "unexpected nested mount in vendor tree")
        mode = stat.S_IMODE(st.st_mode)
        require(not mode & 0o7000, "special permission bits in vendor tree")
        if stat.S_ISDIR(st.st_mode):
            entries[key] = ("d", mode, None, None)
            for child in sorted(os.listdir(p), key=os.fsencode):
                if child != ".git":
                    walk(key + (child,), device)
        elif stat.S_ISLNK(st.st_mode):
            target = os.readlink(p)
            require(target and not os.path.isabs(target), "absolute or empty vendor symlink")
            entries[key] = ("l", mode, target, None)
        elif stat.S_ISREG(st.st_mode):
            entries[key] = ("f", mode, st.st_size, fingerprint_file(p))
        else:
            raise RuntimeError("non-regular vendor entry")
    for k in ROOTS:
        p = root.joinpath(*k)
        st = p.lstat()
        require(stat.S_ISDIR(st.st_mode) and not p.is_symlink(), "vendor root is not real dir")
        walk(k, st.st_dev)
    def resolve(key):
        stack, pending, hops = [], list(key), 0
        while pending:
            comp = pending.pop(0)
            if comp in ("","."):
                continue
            if comp == "..":
                require(len(stack) > 1, "vendor link escape")
                stack.pop()
                continue
            at = tuple(stack + [comp])
            require(at in entries, "vendor link unlisted/dangling target")
            kind, _, value, _ = entries[at]
            if kind == "l":
                hops += 1
                require(hops <= 40 and not os.path.isabs(value), "vendor link cycle or absolute")
                pending = value.split("/") + pending
                continue
            stack.append(comp)
            if pending:
                require(kind == "d", "vendor link has non-directory component")
        final = tuple(stack)
        require(any(final[:len(r)] == r for r in ROOTS), "vendor link target outside permitted trees")
        require(entries[final][0] in ("d","f"), "vendor link unresolved")
        return "/".join(final)
    rows = []
    for key in sorted(entries):
        if key == ("subprojects",):
            continue
        kind,mode,value,h = entries[key]
        rows.append(("/".join(key),kind,mode,value,h,resolve(key) if kind=="l" else None))
    return entries, rows

def copy_vendor(before, src, dst):
    entries, rows = before
    strict_dir(dst / "subprojects")
    for k in ROOTS:
        out = dst.joinpath(*k)
        require(not out.exists() and not out.is_symlink(), "destination already exists")
    keys = [k for k in entries if k != ("subprojects",)]
    dirs = sorted((k for k in keys if entries[k][0] == "d"),key=lambda k:(len(k),k))
    # New independent files only; do not copy Git metadata, hardlinks, ACLs or xattrs.
    for k in dirs:
        dst.joinpath(*k).mkdir(mode=0o700)
    for k in sorted(keys):
        kind,mode,value,h = entries[k]
        if kind == "d":
            continue
        p,q = src.joinpath(*k),dst.joinpath(*k)
        if kind == "l":
            require(p.is_symlink() and os.readlink(p) == value, "vendor link changed")
            os.symlink(value,q)
        else:
            st = p.lstat()
            require(stat.S_ISREG(st.st_mode) and st.st_size == value, "vendor source changed")
            fd = os.open(p,os.O_RDONLY|os.O_CLOEXEC|os.O_NOFOLLOW)
            with os.fdopen(fd,"rb") as f, q.open("xb") as out:
                require(ident(st)==ident(os.fstat(f.fileno())), "vendor source identity changed")
                shutil.copyfileobj(f,out,1<<20)
                require(ident(st)==ident(os.fstat(f.fileno())), "vendor source mutated in copy")
            os.chmod(q,mode)
            require(fingerprint_file(q) == h, "vendor copied file hash differs")
    for k in reversed(dirs):
        os.chmod(dst.joinpath(*k),entries[k][1])
    require(manifest(src)[1] == rows and manifest(dst)[1] == rows, "vendor manifest mismatch after copy")

def capacity(parent):
    strict_dir(parent)
    st = parent.stat()
    require(st.st_uid == os.geteuid() and stat.S_IMODE(st.st_mode) == 0o700,
            "scratch parent must be owner-private mode 700")
    require(st.st_dev != BASE_ROOT.stat().st_dev, "scratch shares baseline /tmp device")
    sv = os.statvfs(parent)
    free = sv.f_bavail * sv.f_frsize
    available = None
    with open("/proc/meminfo","rt",encoding="ascii") as f:
        for line in f:
            if line.startswith("MemAvailable:"):
                fields = line.split()
                require(len(fields)==3 and fields[2]=="kB","MemAvailable format")
                available = int(fields[1])
                break
    require(free >= MIN_FREE, "insufficient scratch disk (need 3 GiB)")
    require(available is not None and available >= MIN_MEM_KIB, "insufficient MemAvailable (need 2 GiB)")
    emit("CAPACITY", disk_free_bytes=free, memory_available_kib=available)

def save(audit,name,data):
    require(re.fullmatch(r"[A-Za-z0-9_.-]+",name) is not None, "bad report path")
    p = audit / name
    with p.open("xb") as f:
        f.write(data)
    os.chmod(p,0o600)
    emit("PRIVATE_GRAPH_FILE", path=str(p), bytes=len(data), sha256=digest(data))

def classify(line):
    try:
        argv = shlex.split(line)
    except ValueError:
        return "review_unparsed"
    if not argv:
        return "blank"
    if any(a in ("&&",";","||","|",">",">>","<") for a in argv):
        return "review_compound"
    first = Path(argv[0]).name
    rest = argv
    if first == "ccache" and len(argv)>1:
        first=Path(argv[1]).name
        rest=argv[1:]
    if first in ("cc","gcc","clang","c++","g++","clang++"):
        return "compiler_compile" if "-c" in rest else "compiler_link_or_probe"
    if first in ("ar","gcc-ar","llvm-ar","ranlib"):
        return "archive_tool"
    if first=="wayland-scanner":
        return "protocol_scanner"
    if first=="meson" and "--internal" in rest:
        return "meson_internal_review"
    if first.startswith("python"):
        return "python_generator_review"
    return "review_other"
def categories(lines):
    return dict(sorted(collections.Counter(classify(x) for x in lines if x.strip()).items()))

def main():
    ap=argparse.ArgumentParser()
    ap.add_argument("--helper-head", required=True)
    ap.add_argument("--scratch-parent", required=True)
    args=ap.parse_args()
    require(re.fullmatch(r"[0-9a-f]{40}",args.helper_head) is not None,"exact helper SHA required")
    repo = strict_dir(Path(__file__).resolve().parents[2])
    require(Path.cwd().resolve() == repo, "run from exact helper checkout root")
    require(Path(__file__).resolve() == repo/HELPER, "unexpected helper path")
    require(gt(repo,"rev-parse","HEAD") == args.helper_head,"helper HEAD mismatch")
    parents=gt(repo,"rev-list","--parents","-n","1","HEAD").split()
    require(parents==[args.helper_head,CAND],"helper branch must be one direct child of candidate")
    require(gt(repo,"diff","--name-status",CAND,args.helper_head)=="A\t"+HELPER,
            "helper commit must add only this script")
    require(fingerprint_file(repo/HELPER,git_blob=True)==gt(repo,"rev-parse","HEAD:"+HELPER),"helper bytes")
    git_clean(repo)
    require(set(gt(repo,"diff","--name-only",BASE,CAND).splitlines())==set(SCROLL_FILES),"candidate diff not exact 3 paths")
    parent=Path(args.scratch_parent)
    require(parent==Path(os.environ["HOME"])/"audit","use explicit verified HOME/audit only")
    before=baseline_snapshot()
    emit("BASELINE_SNAPSHOT",**before)
    capacity(parent)
    audit=Path(tempfile.mkdtemp(prefix="scroll-e4f231c8-",dir=parent))
    os.chmod(audit,0o700)
    strict_dir(audit)
    emit("AUDIT_PATH",path=str(audit),helper_head=args.helper_head,target_head=CAND)
    try:
        # Local exact candidate worktree, no branch commits/checkout of baseline.
        run(["git","-c","core.hooksPath=/dev/null","-C",repo,"worktree","add","--detach",audit/"src",CAND],
            timeout=120)
        src=strict_dir(audit/"src")
        c=strict_dir(src/"compositor")
        verify_source(src,CAND,1)
        vendor=manifest(BASE_ROOT/"compositor")
        save(audit,"vendor-source-manifest.json",raw_json(vendor[1]))
        copy_vendor(vendor,BASE_ROOT/"compositor",c)
        require(fingerprint_file(BASE_ROOT/"compositor/subprojects/wlroots/include/wlr/render/interface.h") ==
                fingerprint_file(c/"subprojects/wlroots/include/wlr/render/interface.h"),"patched ABI header mismatch")
        header=(c/"subprojects/wlroots/include/wlr/render/interface.h").read_text()
        require("wlr_texture_readback_impl" in header and "readback_begin" in header,"patched ABI absent")
        env=clean_env()
        runtime=audit/"runtime"; cache=audit/"cache"
        runtime.mkdir(mode=0o700);cache.mkdir(mode=0o700)
        env.update(XDG_RUNTIME_DIR=str(runtime),XDG_CACHE_HOME=str(cache))
        build=c/"build-scroll-candidate"
        require(not build.exists() and not build.is_symlink(),"candidate build exists")
        opts=["--buildtype=release","-Dcpp_std=c++23","-Db_lto=true","-Dtests=enabled",
              "-Dtest_ipc=enabled","--wrap-mode=nodownload","--force-fallback-for=wlroots-0.20,libliftoff",
              "-Dwlroots:libliftoff=enabled","-Dlibliftoff:default_library=shared",
              "-Dlibliftoff:werror=false","-Dwlroots:renderers=gles2"]
        capacity(parent)
        # Configure only, may run standard Meson compiler sanity probes; never compile intended target.
        save(audit,"meson-setup.log",run(["meson","setup",build,*opts],cwd=c,env=env,timeout=TIMEOUT_SETUP))
        strict_dir(build)
        require(manifest(c)[1]==vendor[1] and manifest(BASE_ROOT/"compositor")[1]==vendor[1],
                "prepared vendor snapshot changed during setup")
        verify_source(src,CAND,1)
        target=build/TARGET
        require(not target.exists() and not target.is_symlink(),"target unexpectedly exists after configure")
        def mi(*opts2):
            return run(["meson","introspect",*opts2,build],env=env)
        targets=mi("--targets")
        options=mi("--buildoptions")
        dependencies=mi("--dependencies")
        for name,data in (("meson-targets.json",targets),("meson-options.json",options),
                          ("meson-dependencies.json",dependencies)):
            save(audit,name,data)
        ts=[x for x in json.loads(targets) if x.get("name")=="scrolling-layout-test"]
        require(len(ts)==1 and ts[0].get("type")=="executable","missing exact scrolling target")
        t=ts[0]
        require(t.get("filename")==[str(target)],"target output path mismatch")
        require(Path(t["defined_in"]).resolve(strict=True)==c/"tests/meson.build","target definition mismatch")
        target_sources=[s for group in t.get("target_sources",[]) for s in group.get("sources",[])]
        require(str(c/"tests/unit/scrolling_layout.cpp") in target_sources,"exact target source not in Meson")
        ov={v["name"]:v["value"] for v in json.loads(options) if "name" in v and "value" in v}
        expected={"buildtype":"release","cpp_std":"c++23","b_lto":True,"tests":"enabled",
                  "test_ipc":"enabled","wrap_mode":"nodownload"}
        for k,v in expected.items():
            require(ov.get(k)==v,"Meson option mismatch: "+k)
        require(set(ov.get("force_fallback_for",[]))=={"wlroots-0.20","libliftoff"},"fallback selection")
        if "wlroots:libliftoff" in ov:
            require(ov["wlroots:libliftoff"]=="enabled","wlroots option")
        if "libliftoff:default_library" in ov:
            require(ov["libliftoff:default_library"]=="shared","libliftoff option")
        graph={str(p):fingerprint_file(p) for p in (build/"build.ninja",build/"meson-private/coredata.dat")}
        query=run(["ninja","-C",build,"-t","query",TARGET],env=env)
        whole=run(["ninja","-C",build,"-t","commands",TARGET],env=env)
        dry=run(["ninja","-C",build,"-n","-v",TARGET],env=env)
        for name,data in (("ninja-target-query.txt",query),("ninja-full-commands.txt",whole),("ninja-dry-plan.txt",dry)):
            save(audit,name,data)
        whole_lines=whole.decode(errors="strict").splitlines()
        dry_lines=[]
        for line in dry.decode(errors="strict").splitlines():
            m=re.match(r"^\[\d+/\d+\] (.+)$",line)
            if m:dry_lines.append(m.group(1))
        require(dry_lines,"no dry plan on expected fresh target")
        require(not target.exists() and not target.is_symlink(),"target built unexpectedly")
        require({str(p):fingerprint_file(p) for p in (build/"build.ninja",build/"meson-private/coredata.dat")}==graph,
                "candidate graph mutated during dry inspection")
        require(manifest(c)[1]==vendor[1] and manifest(BASE_ROOT/"compositor")[1]==vendor[1],
                "vendor changed during graph review")
        emit("OWNED_GRAPH_PATHS",source=str(src),build=str(build),target_planned=str(target),
             target_definition=str(c/"tests/meson.build"),target_source=str(c/"tests/unit/scrolling_layout.cpp"),
             private_wlroots_dir=str(build/"subprojects/wlroots"),
             private_libliftoff_dir=str(build/"subprojects/libliftoff"),
             graph_sha256=graph,vendor_manifest_sha256=digest(raw_json(vendor[1])),
             vendor_entries=len(vendor[1]))
        emit("GRAPH_CATEGORY_RECEIPT",full_command_lines=len(whole_lines),dirty_steps=len(dry_lines),
             full_categories=categories(whole_lines),dirty_categories=categories(dry_lines),
             interpretation="classification only, manual command/paths review required")
        emit("STAGE1_ONLY",status="configure_dry_complete",target_built=False,
             runtime_executed=False,next="manual exact graph review; not native runtime authorization")
    finally:
        require(baseline_snapshot()==before,"baseline binary/graph changed")
        emit("BASELINE_UNCHANGED",binary_count=len(BINARIES),graph_count=len(BASE_GRAPH))

if __name__=="__main__":
    try:
        main()
    except Exception as exc:
        print("STAGE1_STOP: "+str(exc),file=sys.stderr,flush=True)
        sys.exit(1)

