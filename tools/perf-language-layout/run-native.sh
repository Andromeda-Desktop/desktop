#!/usr/bin/env bash
# Execute only after root confirms run171 ended and no residual owned workload.
# Run in the Atlas exact historical checkout; no Git changes, no network/install/device access.
set -eu
umask 077
[ "$(uname -s)" = Linux ] && [ "$(uname -m)" = x86_64 ] || { echo 'UNAVAILABLE: Linux x86_64 fixture only'; exit 1; }
test "$(git rev-parse HEAD^)" = 32bc5ad722b72c894e323b8d77b7d7ec17a40e3d
printf "NATIVE_HARNESS_HEAD=%s\n" "$(git rev-parse HEAD)"
src="$PWD/tools/perf-language-layout"
test "$(git hash-object --no-filters "$src/README.md")" = b1fc112d448bd9f83937975f9ae0a8785ed34fbc
test "$(git hash-object --no-filters "$src/cpp.cpp")" = b4ca6ff72bcbd3e6b43d4f93dbe7c253a94b78e8
test "$(git hash-object --no-filters "$src/rust.rs")" = f54dc54e6efc5821227be3320246254af9d333c2
test "$(git hash-object --no-filters "$src/zig.zig")" = f3144445e7e131b8256bd1c373e570bba8fbc798
command -v timeout >/dev/null && command -v python3 >/dev/null && command -v sha256sum >/dev/null && command -v wc >/dev/null || { echo 'UNAVAILABLE: bounded harness tools'; exit 1; }
work="$(mktemp -d "$HOME/language-layout.XXXXXX")"
cp "$src/README.md" "$src/cpp.cpp" "$src/rust.rs" "$src/zig.zig" "$work/"
cd "$work"
echo "Private scratch: $work"
export ZIG_GLOBAL_CACHE_DIR="$work/zig-global" ZIG_LOCAL_CACHE_DIR="$work/zig-local"
# Do not use any package manager, fetch toolchains or change defaults.
set +e
timeout -k 5s 900s python3 -I -B -u - <<'PY'
import csv, hashlib, os, pathlib, platform, random, re, shutil, stat, statistics, subprocess, time
from itertools import product

# All expected checksums independently reproduced by two workers.
G={100:(14712,448,12928109657655376808,28672,15519352299029823397),
   1000:(146976,4437,7418770601044235356,283968,16301671671870042725),
   10000:(1470048,44371,10051033201140454415,2839744,18431296437176584741)}
class ParityError(RuntimeError): pass
deadline=time.monotonic()+840
R=random.Random(20261224)
if platform.system()!="Linux" or platform.machine()!="x86_64": raise SystemExit("UNAVAILABLE platform")
print("PIN 32bc5ad722b72c894e323b8d77b7d7ec17a40e3d",platform.system(),platform.machine(),"python",platform.python_version(),flush=True)
# Do not inherit compiler/loader remote-wrapper or user-site settings. Use conventional installed local child tools.
ENV={"PATH":"/usr/bin:/bin","HOME":str(pathlib.Path.home()),"LANG":"C","LC_ALL":"C",
     "ZIG_GLOBAL_CACHE_DIR":os.environ["ZIG_GLOBAL_CACHE_DIR"],"ZIG_LOCAL_CACHE_DIR":os.environ["ZIG_LOCAL_CACHE_DIR"]}
def digest(path):
    h=hashlib.sha256()
    with open(path,"rb") as f:
        for b in iter(lambda:f.read(1<<20),b""): h.update(b)
    return h.hexdigest()
def local_binary(exe,name_pattern,user_kind=None):
    if not exe:return None
    p=pathlib.Path(exe)
    if not p.is_absolute():return None
    q=p.resolve(strict=True); st=q.stat()
    if not stat.S_ISREG(st.st_mode) or not os.access(q,os.X_OK) or st.st_mode&0o022 or not re.fullmatch(name_pattern,q.name):return None
    home=pathlib.Path.home().resolve()
    user_ok=(st.st_uid==os.getuid() and ((user_kind=="rustup" and q.is_relative_to(home/".cargo"/"bin")) or
           (user_kind=="rust" and q.is_relative_to(home/".rustup"/"toolchains"))))
    if st.st_uid!=0 and not user_ok:return None
    with q.open("rb") as f: h=f.read(20)
    if len(h)<20 or h[:4]!=bytes.fromhex("7f454c46") or h[4:6]!=bytes.fromhex("0201") or int.from_bytes(h[18:20],"little")!=62:return None
    return str(p),str(q),digest(q)
def bounded(args,seconds,env=None):
    remaining=int(deadline-time.monotonic())
    if remaining<seconds+5: raise TimeoutError("overall benchmark budget")
    try:
        p=subprocess.run(["timeout","-k","2s",str(seconds),*map(str,args)],
          stdout=subprocess.PIPE,stderr=subprocess.PIPE,text=True,timeout=seconds+4,env=ENV if env is None else env)
    except subprocess.TimeoutExpired:
        print("SUBPROCESS_TIMEOUT",args[0],seconds,"stop whole run")
        raise SystemExit(124)
    if p.returncode in (124,137):
        print("SUBPROCESS_TIMEOUT",args[0],p.returncode,(p.stderr or p.stdout)[-1200:],"stop whole run")
        raise SystemExit(p.returncode)
    if p.returncode:
        raise RuntimeError(f"exit {p.returncode}: {(p.stderr or p.stdout)[-1200:]}")
    return p.stdout,p.stderr

def rust_exe():
    rust=shutil.which("rustc")
    if not rust: return None
    rustup=shutil.which("rustup")
    if rustup and os.path.samefile(rust,rustup):
        proxy=local_binary(rustup,r"rustup",user_kind="rustup")
        if proxy is None:return None
        # Choose an *already installed* active toolchain, otherwise listed default. No install/default change.
        out,_=bounded([rustup,"toolchain","list"],10)
        lines=[line for line in out.splitlines() if line.strip()]
        installed=[line.split()[0] for line in lines if "(active" in line]
        if not installed:installed=[line.split()[0] for line in lines if "(default" in line]
        if len(installed)!=1:return None
        out,_=bounded([rustup,"which","--toolchain",installed[0],"rustc"],10)
        binary=out.strip()
        print("LOCAL_RUSTUP",proxy,"installed",installed[0])
        return binary if local_binary(binary,r"rustc",user_kind="rust") else None
    if rustup and pathlib.Path(rust).parent==pathlib.Path(rustup).parent and pathlib.Path(rust).stat().st_uid!=0:
        print("AMBIGUOUS rustc proxy; skipped without invocation");return None
    return rust

try: rust=rust_exe()
except Exception as e: print("UNAVAILABLE rust toolchain",e); rust=None
compilers={
 "cpp":(shutil.which("c++"),["-std=c++20","-O3","-DNDEBUG","-march=x86-64","cpp.cpp","-o","bench-cpp"],["--version"]),
 "rust":(rust,["--edition=2021","-C","opt-level=3","-C","target-cpu=x86-64","rust.rs","-o","bench-rust"],["-vV"]),
 "zig":(shutil.which("zig"),["build-exe","zig.zig","-O","ReleaseSafe","-target","x86_64-linux-gnu","-mcpu","baseline","-lc","-femit-bin=bench-zig"],["version"])}
patterns={"cpp":r"(?:x86_64-linux-gnu-)?(?:g\+\+|c\+\+|clang(?:\+\+)?)(?:-[0-9.]+)?","rust":r"rustc(?:-[0-9.]+)?","zig":r"zig(?:-[0-9.]+)?"}
available=[]
for lang,(exe,flags,version) in compilers.items():
    try:
        local=local_binary(exe,patterns[lang],"rust" if lang=="rust" else None)
    except Exception as e:
        print("UNAVAILABLE",lang,"compiler provenance",e);continue
    if local is None:
        print("UNAVAILABLE",lang,"missing or ambiguous/nonlocal compiler; no install or wrapper");continue
    print("LOCAL_COMPILER",lang,local)
    print("BUILD",lang,[exe,*flags])
    try:
        out,err=bounded([exe,*version],10)
        print("VERSION",lang,(out+err).strip())
        out,err=bounded([exe,*flags],100)
        if out or err: print("BUILD_LOG",lang,(out+err)[-2000:])
        binary=pathlib.Path("bench-"+lang)
        if not binary.is_file() or binary.is_symlink() or not os.access(binary,os.X_OK): raise RuntimeError("missing/nonregular executable")
        print("BINARY",lang,binary.stat().st_size,digest(binary))
        available.append(lang)
    except Exception as e: print("UNAVAILABLE",lang,"build",e)

strides={}
GNU_TIME=None
try:
    t=local_binary("/usr/bin/time",r"time")
    if t:
        out,err=bounded([t[0],"--version"],10)
        if "gnu time" in (out+err).lower(): GNU_TIME=t[0];print("GNU_TIME",t,(out+err).strip())
except Exception as e: print("HWM_UNAVAILABLE",e)
def one(lang,mode,n,kind,block):
    args=["./bench-"+lang,mode,str(n),"64"]
    hwm=None
    if kind=="hwm":
        f=pathlib.Path(f"hwm-{lang}-{mode}-{n}-{block}.txt")
        args=[GNU_TIME,"-f","%M","-o",str(f),*args]
    out,err=bounded(args,25)
    lines=(out+"\n"+err).strip().splitlines()
    if len(lines)!=1: raise ParityError("expected exactly one output line")
    fields=next(csv.reader(lines))
    if len(fields)!=12 or fields[:4]!=[lang,mode,str(n),"64"]: raise ParityError("bad row identity")
    try: warm,warmhash,hits,timedhash,build,scan,stride,payload=map(int,fields[4:])
    except ValueError as e: raise ParityError("noninteger output") from e
    exp=G[n]
    if (payload,warm,warmhash,hits,timedhash)!=exp or (mode=="flat" and stride!=48) or stride<=0 or build<0 or scan<=0:
        raise ParityError("golden/shape mismatch: "+",".join(fields))
    prior=strides.setdefault((lang,mode),stride)
    if prior!=stride: raise ParityError("row stride drift")
    if kind=="hwm":
        try:
            value=int(f.read_text().strip())
            if value>0:hwm=value
        except (OSError,ValueError):pass
        if hwm is None:print("HWM_UNAVAILABLE_SAMPLE",lang,mode,n,block)
    row=[kind,block,*fields,hwm if hwm is not None else ""]
    with open("raw.csv","a",newline="") as f: csv.writer(f).writerow(row)
    return (build,scan,hwm)

with open("raw.csv","w",newline="") as f:
    csv.writer(f).writerow(["kind","block","language","layout","N","rounds","warm_hits","warm_hash","hits","hash","build_ns","scan_ns","stride","payload","max_rss_KiB"])
# Preflight all sizes and both layouts for every language; a failed language pair is excluded and labeled.
ready=[]
for lang in available:
    try:
        for n,mode in product(G,["aos","flat"]): one(lang,mode,n,"golden",0)
        ready.append(lang); print("GOLDEN_PASS",lang)
    except Exception as e: print("UNAVAILABLE",lang,"parity gate",e)
if not ready: raise SystemExit("No available validated language arm")
arms=list(product(ready,["aos","flat"]))
# All arms at every size, interleaved within balanced whole blocks. Each process warms once internally.
warm={}; mem={}; completed=0
for block in range(1,13):
    block_results={}
    order=list(product(G,arms));R.shuffle(order)
    try:
        for n,(lang,mode) in order:
            if deadline-time.monotonic()<210: raise TimeoutError("reserve separate HWM budget")
            block_results[(lang,mode,n)]=one(lang,mode,n,"timing",block)
    except ParityError as e: raise SystemExit("INVALID TIMING PARITY; do not compare prior raw rows: "+str(e))
    except Exception as e:
        print("TIMING_BLOCK_NOT_USED",block,e); break
    for key,value in block_results.items(): warm.setdefault(key,[]).append(value)
    completed=block
    print("COMPLETE_TIMING_BLOCK",block)
# Memory measurement is a separate process series; never merge its times with timing sample.
hwm_completed=0
if GNU_TIME:
    for block in range(1,4):
        order=list(product(G,arms));R.shuffle(order)
        block_results={}
        try:
            for n,(lang,mode) in order: block_results[(lang,mode,n)]=one(lang,mode,n,"hwm",block)
        except ParityError as e: raise SystemExit("INVALID HWM PARITY; do not compare prior raw rows: "+str(e))
        except Exception as e: print("HWM_BLOCK_NOT_USED",block,e);break
        for key,value in block_results.items():
            if value[2] is not None:mem.setdefault(key,[]).append(value[2])
        hwm_completed=block
        print("COMPLETE_HWM_BLOCK",block)
else: print("HWM_UNAVAILABLE existing verified GNU time absent")
print("BALANCED_COUNTS timing_blocks",completed,"hwm_process_blocks",hwm_completed,"arms_per_block",len(arms)*len(G),"timing_rows_used",completed*len(arms)*len(G),"hwm_positive_samples",sum(map(len,mem.values())))
for lang,mode,n in sorted(warm.keys() | mem.keys()):
    x=warm.get((lang,mode,n),[])
    if not x:
        h=mem[(lang,mode,n)]; print("SUMMARY_HWM_ONLY",lang,mode,n,"HWM_samples",len(h),"HWM_KiB_median_max",statistics.median(h),max(h)); continue
    scans=[v[1] for v in x]; builds=[v[0] for v in x]; h=mem.get((lang,mode,n),[])
    q=statistics.quantiles(scans,n=4,method="inclusive") if len(scans)>=2 else [None,None,None]
    print("SUMMARY",lang,mode,n,"samples",len(x),"build_median_ns",statistics.median(builds),
          "scan_median_ns",statistics.median(scans),"scan_IQR",q[0],q[2],"scan_min_max",min(scans),max(scans),
          "HWM_samples",len(h),"HWM_KiB_median_max",(statistics.median(h),max(h)) if h else "unavailable")
for lang in ready:
    for n in G:
        a=warm.get((lang,"aos",n),[]); b=warm.get((lang,"flat",n),[])
        if a and len(a)==len(b):
            print("PAIRED_AOS_OVER_FLAT",lang,n,"blocks",len(a),"scan_ratio_median",statistics.median(x[1]/y[1] for x,y in zip(a,b)))
print("Ordinary interleaved runs only; no p99 from 12 samples; no GPU, native DE or PSS claim.")
PY
rc=$?
set -e
# Preserve original timeout/nonzero exit; raw evidence remains even on incomplete runs.
printf 'LANGUAGE_JOB_EXIT=%s private_scratch=%s\n' "$rc" "$work"
if test -f raw.csv; then
  rows=$(wc -l < raw.csv) || rows=0
  bytes=$(wc -c < raw.csv) || bytes=0
  printf 'RAW_CSV=%s/raw.csv rows_including_header=%s bytes=%s\n' "$work" "$rows" "$bytes"
  if ! sha256sum raw.csv; then printf 'RAW_CSV_HASH_UNAVAILABLE\n'; test "$rc" -ne 0 || rc=1; fi
else
  printf 'RAW_CSV_UNAVAILABLE\n'; test "$rc" -ne 0 || rc=1
fi
# Do not remove scratch or retry silently. Root must record scope terminal/empty before next job.
exit "$rc"
