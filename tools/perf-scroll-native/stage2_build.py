#!/usr/bin/env python3
"""Build the one reviewed scroll unit target. Do not run its binary or tests."""
import argparse, hashlib, importlib.util, os, re, stat, subprocess, sys
from pathlib import Path

def require(ok,message):
    if not ok: raise RuntimeError(message)

def main():
    p=argparse.ArgumentParser()
    p.add_argument("--helper-head",required=True);p.add_argument("--audit",required=True)
    p.add_argument("--inspect-sha256",required=True)
    p.add_argument("--review-sha256",required=True)
    a=p.parse_args()
    require(all(re.fullmatch("[0-9a-f]{64}",x) for x in (a.inspect_sha256,a.review_sha256)),
            "exact separately reviewed digests required")
    require(os.environ.get("PATH")=="/usr/bin:/bin" and
            not any(k.startswith(("LD_","PYTHON")) or k in
                    ("DISPLAY","WAYLAND_DISPLAY","WAYLAND_SOCKET","DBUS_SESSION_BUS_ADDRESS","DBUS_SYSTEM_BUS_ADDRESS")
                    for k in os.environ),"start with same clean Stage1 env, no GUI or loader overrides")
    repo=Path(__file__).resolve().parents[2]
    f=repo/"tools/perf-scroll-native/inspect_graph.py"
    require(f.resolve(strict=True)==f and stat.S_ISREG(f.lstat().st_mode),"inspect helper is not regular")
    data=f.read_bytes()
    require(hashlib.sha256(data).hexdigest()==a.inspect_sha256,"inspection helper bytes differ")
    mod=importlib.util.module_from_spec(importlib.util.spec_from_file_location("pinned_inspection",f))
    exec(compile(data,str(f),"exec"),mod.__dict__)
    # Recompute the complete inspection inside this invocation. A changed graph stops.
    report,ctx=mod.review(a.helper_head,a.audit,False)
    repo,s,src,c,build,audit,env,baseline,wraplock,rsp,secondary=ctx
    require(not report["issues"],"static inspection problems remain; do not build")
    require(not report["lexical_paths"].get("REVIEW_OTHER"),"unaccounted lexical path; re-review")
    require(s.digest(s.raw_json(report))==a.review_sha256,
            "manual review receipt digest does not match current graph/tool inventory")
    require(Path(__file__).resolve()==repo/mod.BUILD,"wrong build helper path")
    require(mod.wraplock_receipt(s,src)==wraplock,"wraplock changed before build")
    require(not (build/mod.RSP_FILE).exists() and not (build/mod.RSP_FILE).is_symlink(),
            "response file already exists before build")
    require(mod.secondary_receipt(s,src,env)==secondary,"secondary tools or generators changed before build")
    s.capacity(audit.parent)
    target=build/s.TARGET
    tmp=audit/"tmp-build"; tmp.mkdir(mode=0o700)
    env.update(TMPDIR=str(tmp))
    # No test runner, target launch, compiler install or change to platform configuration.
    # Real hub's global command scope/deadline supplies descendant cleanup. Avoid a
    # separate Python timeout that could leave an in-progress Ninja child alive.
    log=audit/"stage2-build.log"
    try:
        with log.open("xb") as out:
            os.fchmod(out.fileno(),0o600)
            s.emit("STAGE2_BUILD_START",head=s.CAND,target=s.TARGET,jobs=2,
                   review_sha256=a.review_sha256,runtime_executed=False)
            completed=subprocess.run(["ninja","-C",str(build),"-j","2",s.TARGET],cwd=build,env=env,
                                     stdin=subprocess.DEVNULL,stdout=out,stderr=subprocess.STDOUT,check=False)
        s.emit("BUILD_LOG",path=str(log),bytes=log.stat().st_size,sha256=s.fingerprint_file(log),
               exit_code=completed.returncode)
        if completed.returncode!=0:
            with log.open("rb") as r:
                r.seek(max(0,log.stat().st_size-16000)); print(r.read().decode(errors="replace"),flush=True)
            raise RuntimeError("build failed; no runtime attempt")
        require(target.resolve(strict=True)==target and stat.S_ISREG(target.lstat().st_mode),"built target is not regular")
        require(os.access(target,os.X_OK),"expected executable permission absent")
        for rel,sha in mod.GRAPH_SHA.items():
            require(s.fingerprint_file(build/rel)==sha,"graph changed during build: "+rel)
        s.verify_source(src,s.CAND,1)
        require(s.digest(s.raw_json(s.manifest(c)[1]))==mod.FILES["vendor-source-manifest.json"][1],"vendor source changed during build")
        # Static ELF inspection only. ldd and all target execution remain forbidden.
        readelf=Path("/usr/bin/readelf").resolve(strict=True)
        require(str(readelf)==secondary["tools"]["readelf"]["canonical"] and
                s.fingerprint_file(readelf)==secondary["tools"]["readelf"]["sha256"] and
                stat.S_ISREG(readelf.lstat().st_mode),"unexpected or changed readelf")
        for name,args in (("stage2-target-elf-header.txt",["-hW"]),
                          ("stage2-target-elf-dynamic.txt",["-dW"]),
                          ("stage2-target-elf-program.txt",["-lW"]),
                          ("stage2-target-elf-sections.txt",["-SW"])):
            payload=s.run([readelf,*args,target],env=env)
            s.save(audit,name,payload)
            if name=="stage2-target-elf-dynamic.txt":
                s.emit("ELF_DYNAMIC",text=payload.decode(errors="strict"),readelf_sha256=s.fingerprint_file(readelf))
        require(mod.wraplock_receipt(s,src)==wraplock,"wraplock changed during build")
        require(not (build/mod.RSP_FILE).exists() and not (build/mod.RSP_FILE).is_symlink(),
                "unexpected response file retained after successful build")
        s.emit("STAGE2_BUILD_ONLY",target=str(target),sha256=s.fingerprint_file(target),
               bytes=target.stat().st_size,head=s.CAND,runtime_executed=False,
               next="independent static load/constructor review before any execution")
    finally:
        require(s.baseline_snapshot()==baseline,"baseline binary/graph changed")
        s.emit("BASELINE_UNCHANGED",binary_count=len(s.BINARIES),graph_count=len(s.BASE_GRAPH))
        require(mod.wraplock_receipt(s,src)==wraplock,"wraplock changed during build/failure")
        s.emit("WRAPLOCK_UNCHANGED",**wraplock)
if __name__=="__main__":
    try: main()
    except Exception as e: print("STAGE2_STOP: "+str(e),file=sys.stderr);sys.exit(1)
