#!/usr/bin/env python3
"""Read only seven already-built layout objects and eight exact commands; no compiler/test."""
import argparse,hashlib,importlib.util,json,os,re,shlex,stat,sys
from pathlib import Path

PREVIOUS_HELPER="9dcd7ba0057d510b3ea14cc6cc089d9095eda839"
METADATA_SCRIPT="tools/perf-scroll-native/geometry_plan.py"
STAGE1_SHA="4b2cb8cf1d1e3c17524ea452eb9b2459b7cd87596d5c8a9525d4e722090aed66"
CAND="e4f231c814fb2269efcccc7ff4268edc488e5e6b"
BASE_GRAPH={
 "compositor/build-baseline-patched/build.ninja":"233adff336abaf032b45c12626e041b265457d3fd804190dd877864d192062bd",
 "compositor/build-baseline-patched/meson-private/coredata.dat":"884f2bd5e471b5d76e07ea4a06cc58ffdc6606cf59bfab84e8bc5e9132fde29b",
 "shell/build-audit/build.ninja":"eea9c5a692065363a6d75e3dbca9483eacc5bc3c1823033efdf4108e3b603078",
 "shell/build-audit/meson-private/coredata.dat":"72c81076bdac0a20524af0809225dfb167e852ed18baf5a304079032fd64f41c"}
AUDIT="scroll-e4f231c8-qeovy6rp"
GRAPH={"build.ninja":"55e860e2a7d6465c0f76741555055210798a0cebebd5c6f14fb4e69d26a9e28a",
       "meson-private/coredata.dat":"db0ddd2ac85de9dd2964960827e1f65b7301faeccab29fafde16d6959327cdcc"}
FILES={"ninja-full-commands.txt":("5f0240b089f72aa010934cdfc8b7935aad4c5fa03fd0f9db880963f31b857631",438376),
       "stage2-build.log":("38ead0ff4b576fa08301943f2936c4a30f72adf8c2ccf457dee99c71c5ceb6be",57409)}
TARGET="tests/scrolling-layout-test"
TARGET_SHA="ef38ba419e0082232abcc17297bcccb1ef7de79a1ebbe8aaece7ede395dd7eb2"
READ_ELF_SHA="a72f12f3dd8c560554a3ba818bcecbda9178db5befbcc64d91bbb6a241fc21bc"
CXX_SHA="f04191f6a7b2cd7d9a62e1745872b8a6088791e5af6955488c69c9b2c4668bc9"
CCACHE_SHA="92247b58bdeb29b7226ca0370bfa838d3d9a5bf995edccf20362d58a4a0c549c"
ROWS=(
 (4,"tests/scrolling-layout-test.p/unit_scrolling_layout.cpp.o",
  "compositor/tests/unit/scrolling_layout.cpp","f38b0bb7764402156ce3fa32988389d1b53e2c2e"),
 (91,"libandromeda-pure.a.p/src_layout_layout.cpp.o",
  "compositor/src/layout/layout.cpp","bea1606d3dee54543702bb36aeabd9bed0af5d13"),
 (94,"libandromeda-pure.a.p/src_layout_scrolling.cpp.o",
  "compositor/src/layout/scrolling.cpp","6972bed01e728f394c5836e42e016816f9eff3a3"),
 (95,"libandromeda-pure.a.p/src_layout_dwindle.cpp.o",
  "compositor/src/layout/dwindle.cpp","71b094a6ade2b96133dc872ea22cb254e1f73ee0"),
 (96,"libandromeda-pure.a.p/protocols_dwindle_tree.cpp.o",
  "protocol/dwindle_tree.cpp","73d91aaf3378c2312785ac7770d4b27e06c1bb65"),
 (102,"libandromeda-pure.a.p/src_layout_master.cpp.o",
  "compositor/src/layout/master.cpp","39f62ca1d8a903630565eb3c7d2c0bf54b940efc"),
 (103,"libandromeda-pure.a.p/src_layout_floating.cpp.o",
  "compositor/src/layout/floating.cpp","4156a37b455ce82cdf86b6c2a509bb6eb652877d"))
HEADERS={
 "compositor/src/layout/scrolling.h":"95514515373d72fe87edebaeff16f34042a0db9c",
 "compositor/src/layout/layout.h":"4765474c4d145afc0b42fc25371fe99a034692b8",
 "compositor/src/config/config.h":"b3e9ee9f8ed9e5d94c8174ecc2435665e0a82f2c",
 "compositor/src/layout/tab_state.h":"b54bc08e45fd9d888c9ca53b1b69f9bc36296ec2",
 "protocol/dwindle_tree.h":"309fe41b083a56a1bfc5257746500d0b30d66ab7"}
WRAP_REL="compositor/subprojects/.wraplock"
WRAP_SHA="e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"

def req(ok,msg):
    if not ok: raise RuntimeError(msg)

def main():
    ap=argparse.ArgumentParser()
    ap.add_argument("--helper-head",required=True)
    args=ap.parse_args()
    req(re.fullmatch("[0-9a-f]{40}",args.helper_head),"exact metadata helper SHA required")
    req(os.environ.get("PATH")=="/usr/bin:/bin" and
        not any(k.startswith(("LD_","PYTHON")) or k in ("DISPLAY","WAYLAND_DISPLAY","WAYLAND_SOCKET",
                "DBUS_SESSION_BUS_ADDRESS","DBUS_SYSTEM_BUS_ADDRESS") for k in os.environ),
        "same sanitized metadata invocation required")
    repo=Path(__file__).resolve(strict=True).parents[2]
    req(Path.cwd().resolve(strict=True)==repo and Path(__file__).resolve(strict=True)==repo/METADATA_SCRIPT,
        "run from exact review helper checkout")
    helper=repo/"tools/perf-scroll-native/stage1.py"
    req(helper.resolve(strict=True)==helper and stat.S_ISREG(helper.lstat().st_mode),"bad Stage1 file")
    data=helper.read_bytes()
    req(hashlib.sha256(data).hexdigest()==STAGE1_SHA,"Stage1 helper hash changed")
    s=importlib.util.module_from_spec(importlib.util.spec_from_file_location("pinned_stage1",helper))
    exec(compile(data,str(helper),"exec"),s.__dict__)
    req(s.gt(repo,"rev-parse","HEAD")==args.helper_head,"metadata helper HEAD mismatch")
    req(s.gt(repo,"rev-list","--parents","-n","1","HEAD").split()==[args.helper_head,PREVIOUS_HELPER],
        "must be direct child of run207 helper")
    req(s.gt(repo,"diff","--name-status",PREVIOUS_HELPER,args.helper_head)=="A\t"+METADATA_SCRIPT,
        "metadata helper commit must add only this script")
    req(s.fingerprint_file(repo/METADATA_SCRIPT,git_blob=True)==s.gt(repo,"rev-parse","HEAD:"+METADATA_SCRIPT),
        "metadata helper tracked blob differs")
    s.git_clean(repo)
    parent=s.strict_dir(Path(os.environ["HOME"])/"audit")
    audit=s.strict_dir(parent/AUDIT)
    for p in (parent,audit):
        st=p.lstat()
        req(st.st_uid==os.geteuid() and stat.S_IMODE(st.st_mode)==0o700,"private root differs")
    src=s.strict_dir(audit/"src")
    build=s.strict_dir(src/"compositor/build-scroll-candidate")
    target=build/TARGET
    env=s.clean_env()
    env.update(XDG_RUNTIME_DIR=str(audit/"runtime"),XDG_CACHE_HOME=str(audit/"cache"),CCACHE_DISABLE="1")
    baseline=s.baseline_snapshot()
    req(baseline["graph_sha256"]==BASE_GRAPH,"baseline graph differs")
    s.verify_source(src,CAND,1)
    for rel,sha in GRAPH.items():
        req(s.fingerprint_file(build/rel)==sha,"candidate graph changed "+rel)
    for rel,(sha,size) in FILES.items():
        p=audit/rel
        req(p.resolve(strict=True)==p and p.stat().st_uid==os.geteuid() and
            stat.S_IMODE(p.stat().st_mode)==0o600 and p.stat().st_size==size and
            s.fingerprint_file(p)==sha,"run191/207 file differs "+rel)
    req(target.resolve(strict=True)==target and target.stat().st_size==1238560 and
        s.fingerprint_file(target)==TARGET_SHA,"exact run207 target changed")
    def lock_check():
        f=src/WRAP_REL;st=f.lstat()
        req(f.resolve(strict=True)==f and stat.S_ISREG(st.st_mode) and st.st_nlink==1 and
            st.st_uid==os.geteuid() and stat.S_IMODE(st.st_mode)==0o644 and st.st_size==0 and
            s.fingerprint_file(f)==WRAP_SHA,"wraplock changed")
        return (st.st_dev,st.st_ino,st.st_mtime_ns,st.st_uid,st.st_gid,st.st_nlink,st.st_mode,st.st_size)
    lock=lock_check()
    req(lock==(2050,10769681,1798061826995209577,1000,1000,1,stat.S_IFREG|0o644,0),
        "wraplock identity no longer run207")
    for rel,sha in HEADERS.items(): s.verify_regular_blob(src,CAND,rel,sha)
    cxx=Path("/usr/bin/c++").resolve(strict=True)
    ccache=Path("/usr/bin/ccache").resolve(strict=True)
    readelf=Path("/usr/bin/readelf").resolve(strict=True)
    for p,sha in ((cxx,CXX_SHA),(ccache,CCACHE_SHA),(readelf,READ_ELF_SHA)):
        st=p.lstat()
        req(p.is_relative_to("/usr/bin") and stat.S_ISREG(st.st_mode) and st.st_uid==0 and
            not st.st_mode&0o022 and s.fingerprint_file(p)==sha,"installed tool differs "+str(p))
    def parse_driver(argv,compile):
        if Path(argv[0]).name=="ccache":
            req(compile and argv[0] in ("ccache","/usr/bin/ccache") and
                (Path("/usr/bin")/Path(argv[0]).name).resolve(strict=True)==ccache,
                "unexpected cache wrapper")
            driver=argv[1]; rest=argv[2:]
        else: driver=argv[0];rest=argv[1:]
        req(driver in ("c++","/usr/bin/c++") and
            (Path("/usr/bin")/Path(driver).name).resolve(strict=True)==cxx,
            "unexpected C++ driver")
        req(not any(x in ("&&",";","||","|",">",">>","<") or x.startswith("@") for x in rest),
            "unexpected command shell/response")
        return rest
    whole=(audit/"ninja-full-commands.txt").read_text().splitlines()
    req(len(whole)==519,"run191 command count changed")
    receipts=[]
    for line_no,obj,rel,blob in ROWS:
        canonical_source=src/rel
        s.verify_regular_blob(src,CAND,rel,blob)
        command=whole[line_no-1];argv=shlex.split(command)
        rest=parse_driver(argv,True)
        req(rest.count("-o")==1 and rest[rest.index("-o")+1]==obj,
            "unexpected object output line "+str(line_no))
        req(rest.count("-c")==1 and rest.index("-c")+1<len(rest),"compile operand unparsed")
        supplied=build/rest[rest.index("-c")+1]
        req(supplied.resolve(strict=True)==canonical_source,"source operand differs line "+str(line_no))
        f=build/obj;st=f.lstat()
        req(f.resolve(strict=True)==f and f.is_relative_to(build) and stat.S_ISREG(st.st_mode) and
            st.st_uid==os.geteuid() and st.st_nlink==1 and not st.st_mode&0o7022 and st.st_size>0,
            "object not canonical owned regular "+obj)
        obj_sha=s.fingerprint_file(f)
        header=s.run([readelf,"-hW",f],env=env).decode(errors="strict")
        req(re.search(r"Type:\s+REL\b",header) is not None,"expected relocatable object "+obj)
        receipts.append({"graph_line":line_no,"source":rel,"source_git_blob":blob,
             "object":obj,"object_sha256":obj_sha,"object_bytes":st.st_size,
             "compile_command":command,"compile_command_sha256":s.digest(command.encode()),
             "argv":argv,"elf_header":header})
    line=whole[518];argv=shlex.split(line);rest=parse_driver(argv,False)
    req(rest.count("-o")==1 and rest[rest.index("-o")+1]==TARGET and "-c" not in rest,
        "exact original target link line differs")
    req(sum(1 for item in rest if item==ROWS[0][1])==1,"original unit object not linked exactly once")
    out=audit/"geometry-seven-object"
    req(not out.exists() and not out.is_symlink(),"new isolated output directory already exists")
    # Nothing is created here. Do not guess which link switches to retain. Report exact
    # original link line and concrete compile/object proof for independent review.
    result={"candidate":CAND,"target_sha256":TARGET_SHA,"graph":GRAPH,
           "known_command_plan_sha256":FILES["ninja-full-commands.txt"][0],
           "original_link_line":519,"original_link_command":line,
           "original_link_command_sha256":s.digest(line.encode()),"original_link_argv":argv,
           "seven_objects":receipts,"cxx_sha256":CXX_SHA,"readelf_sha256":READ_ELF_SHA,
           "proposed_new_output_directory":str(out),"built_or_executed":False}
    for rec in receipts:
        req(s.fingerprint_file(build/rec["object"])==rec["object_sha256"],"object changed in review")
    for rel,sha in GRAPH.items():
        req(s.fingerprint_file(build/rel)==sha,"graph changed in review")
    req(s.fingerprint_file(target)==TARGET_SHA and s.baseline_snapshot()==baseline and lock_check()==lock,
        "target/baseline/wraplock changed during review")
    s.emit("GEOMETRY_NO_BUILD_PLAN",**result)
    s.emit("MANUAL_FLAG_REVIEW_REQUIRED",sha256=s.digest(s.raw_json(result)),
           interpretation="eight exact command lines and seven object receipts only; no link or runtime")
if __name__=="__main__":
    try: main()
    except Exception as exc: print("GEOMETRY_PLAN_STOP: "+str(exc),file=sys.stderr);sys.exit(1)
