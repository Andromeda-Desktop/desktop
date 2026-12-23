#!/usr/bin/env python3
"""Link exactly seven reviewed layout objects; static ELF metadata only, never run target."""
import argparse,hashlib,importlib.util,json,os,re,resource,shlex,stat,subprocess,sys
from pathlib import Path

PREVIOUS_HELPER="554b8a955ed5c4df7da7a337c049c89351a20cbc"
METADATA_SCRIPT="tools/perf-scroll-native/geometry_link.py"
PLAN_SCRIPT="tools/perf-scroll-native/geometry_plan.py"
PLAN_SHA="9eb3a4249f3a976be30b4ad7407c50d4a5e86753e62529a7a1bace8a6b42afcd"
REVIEW_SHA="4d500695bc854a959a019c1144b138f665f979fda3ec7d02a40b06fa3837a46f"
LINK_LINE_SHA="4cb208f18058719705cd71b798049c242298382d02c63b314400aefe0ae91d59"
LINK_FLAGS=("-flto=2","-Wl,--as-needed","-Wl,--no-undefined","-Wl,-O1")
STANDARD_NEEDED={"libstdc++.so.6","libm.so.6","libgcc_s.so.1","libc.so.6"}
MIN_LINK_MEM_KIB=4*1024**2
LINK_PROCESS_AS_LIMIT=1536*1024**2
LINK_PROCESS_CPU_LIMIT=180
MAKE_SHA="9018663161af324a74326c035cfd05408cba13a26c1f6b801cf5f3195f2bee40"
SECONDARY_REVIEWED={
 "gcc-ar":("gcc-ar","9d3b7bf4d2c017e1e553301d41b697ec72a0f24b00a5fe4e84029121529585b9"),
 "sh":("bash","c14c8f498f3be96f076ceb07d65dba584a86dca3c86b5dce65ed0f6cae73358d"),
 "cat":("cat","d8b2f1d688e836732b3cb85c3ddf7285714c75dfab3c1fdcf5b55f4174d01791"),
 "sed":("sed","c16be69e87ba0f9c5f364e3d25060d872629e26ba9db8681ad962f4485f6f31a"),
 "awk":("gawk","e01e4c065306928be66d2b5693c37f19e55cf288d97554bb43b2f726f4bd7425"),
 "nm":("nm","b16707aadd1c1953f51fa32d462b2d463a54031f7a743d63e8333c6bf3985abd"),
 "readelf":("readelf","a72f12f3dd8c560554a3ba818bcecbda9178db5befbcc64d91bbb6a241fc21bc"),
 "od":("od","9f2562026883a1dc26a163874dacedc9b8ca7d0f8743250b0a6828535e4ef015")}
ACTUAL_OBJECTS={
 4:(2867344,"4a7eef4129ffa8882f35e3b965d464a70c0f90350a4912bc1f01236c146d3f03","38d3e5163769bae7a5fa57eefbfd8cfc98379671a37c17bc295fe3b994546e94"),
 91:(150768,"31fe1cb922c94289bbd00628f1da5387c9e68bd0e96209243409e97fb32013e8","c16ec2e338aa26d7d6300759920c6186f30245c25a2352ac16f630d8d416ae4e"),
 94:(640544,"81291f97018280c4f55375a69ab1e2783ab41df2d1c5b9f82ae626ecf9b81bce","e58a651f5cbe1e6201fd64afb70e39baeed90d01b936a16e5ea9a682fd6d9194"),
 95:(300696,"baddc4bb46f63fd3fb327eca6581cb8b591290bfc93dc461762a5872de7e2b83","9d9cebab283a914b2294c5034e17999b958e529c9d1d2dc68cd47042d68d19e7"),
 96:(169232,"1e7dc638f4c4221260a2e3512341d98fe0584ecb78d3801c1669596c9100bc06","f5f09772857013cce028ee1a7b00880c4db0473aaf422da1a46b1008a9110e1c"),
 102:(451424,"4626333652d53877c8589a00a615c56dbdb32ed973b653ea99a00d682b5e623b","7b26437fddb5b8901ae6a639bac03a5439d077762aad1c8a8b042b17e15c6a3d"),
 103:(70480,"c3fb972acd0e20eec98e2696eb762d58c180d157ed00f3017bf85502de44c113","66d6f7f086b73a1ae820aaab172e85ba8a0e4e14b2edfe7e1e9b6a3c4bd4ccad"),
}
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
    ap.add_argument("--review-sha256",required=True)
    ap.add_argument("--make-sha256",required=True)
    args=ap.parse_args()
    req(args.review_sha256==REVIEW_SHA,"explicit reviewed run214 digest required")
    req(args.make_sha256==MAKE_SHA,"exact independently reviewed run215 make SHA required")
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
        "must be direct child of run214 metadata helper")
    req(s.gt(repo,"diff","--name-status",PREVIOUS_HELPER,args.helper_head)=="A\t"+METADATA_SCRIPT,
        "link helper commit must add only this script")
    req(s.fingerprint_file(repo/METADATA_SCRIPT,git_blob=True)==s.gt(repo,"rev-parse","HEAD:"+METADATA_SCRIPT),
        "metadata helper tracked blob differs")
    req(s.fingerprint_file(repo/PLAN_SCRIPT)==PLAN_SHA,"reviewed metadata helper changed")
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
        req((st.st_size,obj_sha,s.digest(command.encode()))==ACTUAL_OBJECTS[line_no],
            "object or compile receipt no longer exact run214")
        header=s.run([readelf,"-hW",f],env=env).decode(errors="strict")
        req(re.search(r"Type:\s+REL\b",header) is not None,"expected relocatable object "+obj)
        receipts.append({"graph_line":line_no,"source":rel,"source_git_blob":blob,
             "object":obj,"object_sha256":obj_sha,"object_bytes":st.st_size,
             "compile_command":command,"compile_command_sha256":s.digest(command.encode()),
             "argv":argv,"elf_header":header})
    line=whole[518];argv=shlex.split(line);rest=parse_driver(argv,False)
    req(s.digest(line.encode())==LINK_LINE_SHA and rest[3:7]==[
        "-flto=auto","-Wl,--as-needed","-Wl,--no-undefined","-Wl,-O1"],
        "original link line or retained flags changed")
    req(rest.count("-o")==1 and rest[rest.index("-o")+1]==TARGET and "-c" not in rest,
        "exact original target link line differs")
    req(sum(1 for item in rest if item==ROWS[0][1])==1,"original unit object not linked exactly once")
    out=audit/"geometry-seven-object"
    req(not out.exists() and not out.is_symlink(),"new isolated output directory already exists")
    # Recompute entire no-build receipt exactly before deriving the reviewed link.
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
    req(s.digest(s.raw_json(result))==REVIEW_SHA,"complete run214 review digest no longer matches")
    s.capacity(parent)
    available=None
    with open("/proc/meminfo","rt",encoding="ascii") as f:
        for line2 in f:
            if line2.startswith("MemAvailable:"):
                fields=line2.split()
                req(len(fields)==3 and fields[2]=="kB","MemAvailable format")
                available=int(fields[1]); break
    req(available is not None and available>=MIN_LINK_MEM_KIB,"need 4 GiB MemAvailable before bounded link")
    # Deliberately preserve original retained optimization/link flags except LTO
    # worker count auto -> two (GCC documented), not a runtime speed comparison.
    # Retain standard -lm only. No whole archives, graphics, rpath, -lrt/-ldl,
    # libtomlplusplus or substitute symbol stubs. A missing symbol stops.
    req("-lm" in rest and len(receipts)==7,"expected math runtime/objects absent")
    # GCC -flto=n uses installed make to limit parallel LTO steps. Pin MAKE to
    # this existing root-owned executable and separately reviewed hash before any writes.
    make=Path("/usr/bin/make").resolve(strict=True)
    mst=make.lstat()
    req(make==Path("/usr/bin/make") and stat.S_ISREG(mst.st_mode) and
        mst.st_uid==0 and not mst.st_mode&0o022 and mst.st_size==282480,"unexpected installed make")
    make_sha=s.fingerprint_file(make)
    req(make_sha==MAKE_SHA,"installed make differs from reviewed fingerprint")
    secondary={}
    for name,(base,sha) in SECONDARY_REVIEWED.items():
        f=(Path("/usr/bin")/name).resolve(strict=True); fst=f.lstat()
        req(f==Path("/usr/bin")/base and stat.S_ISREG(fst.st_mode) and
            fst.st_uid==0 and not fst.st_mode&0o022 and s.fingerprint_file(f)==sha,
            "previously reviewed secondary installed tool differs "+name)
        secondary[name]={"canonical":str(f),"sha256":sha}
    req(Path("/bin/sh").resolve(strict=True)==Path(secondary["sh"]["canonical"]),
        "explicit shell alias differs")
    out.mkdir(mode=0o700)
    req(out.resolve(strict=True)==out and out.stat().st_uid==os.geteuid() and
        stat.S_IMODE(out.stat().st_mode)==0o700,"new private link output root not safe")
    for d in ("tmp","cache","runtime"):
        (out/d).mkdir(mode=0o700)
    env.update(TMPDIR=str(out/"tmp"),XDG_CACHE_HOME=str(out/"cache"),XDG_RUNTIME_DIR=str(out/"runtime"),
               CCACHE_DISABLE="1",CCACHE_CONFIGPATH="/dev/null")
    for key in ("MAKEFLAGS","MFLAGS","GNUMAKEFLAGS","MAKELEVEL"):
        env.pop(key,None)
    env["MAKE"]=str(make)
    alt=out/"scrolling-layout-geometry-only-test"
    args=[str(cxx),"-o",str(alt),str(build/receipts[0]["object"]),*LINK_FLAGS,
          *[str(build/rec["object"]) for rec in receipts[1:]],"-lm"]
    req(len(args)==15 and sum(x.endswith(".o") for x in args)==7 and
        not alt.exists() and not alt.is_symlink(),"derived link argument count/path differs")
    log=out/"geometry-link.log"
    # Soft per-process limits inherited by linker/LTO workers. Two LTO jobs;
    # the existing hub scope/deadline remains responsible for wall-time cleanup.
    # Do not use an independent Python timeout that could leave descendants.
    limits=((resource.RLIMIT_AS,LINK_PROCESS_AS_LIMIT),(resource.RLIMIT_CPU,LINK_PROCESS_CPU_LIMIT))
    previous=[]
    try:
        for kind,cap in limits:
            old=resource.getrlimit(kind)
            actual=min([cap]+[n for n in old if n!=resource.RLIM_INFINITY])
            resource.setrlimit(kind,(actual,old[1]))
            previous.append((kind,old,actual))
        with log.open("xb") as f:
            os.fchmod(f.fileno(),0o600)
            s.emit("GEOMETRY_LINK_START",candidate=CAND,review_sha256=REVIEW_SHA,
                   command=args,make_sha256=make_sha,reviewed_secondary=secondary,lto_workers=2,
                   per_process_limits=[(kind,actual) for kind,_,actual in previous],
                   runtime_executed=False,
                   difference="original LTO auto -> explicit 2, same compiled O3 C++23 objects, no graphics archives/libraries")
            done=subprocess.run(args,cwd=out,env=env,stdin=subprocess.DEVNULL,stdout=f,
                                stderr=subprocess.STDOUT,check=False)
    finally:
        for kind,old,_ in reversed(previous): resource.setrlimit(kind,old)
        for rec in receipts:
            req(s.fingerprint_file(build/rec["object"])==rec["object_sha256"],"input object changed during link")
        for rel,sha in GRAPH.items():
            req(s.fingerprint_file(build/rel)==sha,"graph changed during link")
        s.verify_source(src,CAND,1)
        req(s.fingerprint_file(target)==TARGET_SHA and s.baseline_snapshot()==baseline and lock_check()==lock,
            "target/baseline/wraplock changed during link")
    s.emit("GEOMETRY_LINK_LOG",path=str(log),bytes=log.stat().st_size,sha256=s.fingerprint_file(log),
           exit_code=done.returncode)
    if done.returncode!=0:
        with log.open("rb") as f:
            f.seek(max(0,log.stat().st_size-16000))
            print(f.read().decode(errors="replace"),flush=True)
        raise RuntimeError("exact seven-object link failed; no library fallback or runtime attempt")
    st=alt.lstat()
    req(alt.resolve(strict=True)==alt and stat.S_ISREG(st.st_mode) and st.st_uid==os.geteuid() and
        st.st_nlink==1 and st.st_size>0 and os.access(alt,os.X_OK),"alternate link output invalid")
    target_sha=s.fingerprint_file(alt)
    req(s.fingerprint_file(readelf)==READ_ELF_SHA,"readelf changed before static review")
    static={}
    for name,flags in (("header",["-hW"]),("program",["-lW"]),("dynamic",["-dW"]),
                       ("sections",["-SW"]),("relocations",["-rW"]),("symbols",["-sW"])):
        payload=s.run([readelf,*flags,alt],env=env)
        s.save(out,"geometry-elf-"+name+".txt",payload)
        static[name]=payload.decode(errors="strict")
    needed=re.findall(r"\(NEEDED\)\s+Shared library: \[([^]]+)\]",static["dynamic"])
    req(needed and len(needed)==len(set(needed)) and set(needed)<=STANDARD_NEEDED and
        {"libc.so.6","libstdc++.so.6"}<=set(needed),"nonstandard direct ELF dependency; HOLD")
    req(not re.search(r"\((?:RPATH|RUNPATH|AUDIT|DEPAUDIT|FILTER|AUXILIARY)\)",static["dynamic"]),
        "unexpected loader path/audit/filter tag; HOLD")
    arrays={}
    for sec in (".preinit_array",".init_array",".fini_array"):
        if re.search(r"\]\s+"+re.escape(sec)+r"\s+",static["sections"]):
            payload=s.run([readelf,"-x",sec,alt],env=env)
            s.save(out,"geometry-"+sec[1:]+".txt",payload)
            arrays[sec]=payload.decode(errors="strict")
    req(s.fingerprint_file(alt)==target_sha and s.fingerprint_file(target)==TARGET_SHA and
        s.baseline_snapshot()==baseline and lock_check()==lock,"artifact/baseline changed in static review")
    s.emit("GEOMETRY_ELF_DYNAMIC",text=static["dynamic"],constructor_arrays=arrays)
    s.emit("GEOMETRY_LINK_ONLY",candidate=CAND,target=str(alt),sha256=target_sha,bytes=st.st_size,
           needed=needed,standard_direct_dependency_gate=True,runtime_executed=False,
           next="independent constructor/dependency and isolation review; no target execution")
if __name__=="__main__":
    try: main()
    except Exception as exc: print("GEOMETRY_PLAN_STOP: "+str(exc),file=sys.stderr);sys.exit(1)
