#!/usr/bin/env bash
# Reviewed timing-only fixture: execute only after root verifies exact commit/script hash and released scope.
# Run in the Atlas exact checkout; no Git changes, no network/install/device access.
# Entrypoint must be invoked by root's clean-environment wrapper, not an inherited shell.
set -eu
umask 077
[ "$PATH" = /usr/bin:/bin ] && [ "$LANG" = C ] && [ "$LC_ALL" = C ] || { echo 'UNAVAILABLE: clean environment required'; exit 1; }
case "$HOME" in /*) ;; *) echo 'UNAVAILABLE: absolute private HOME required'; exit 1;; esac
[ "$(uname -s)" = Linux ] && [ "$(uname -m)" = x86_64 ] || { echo 'UNAVAILABLE: Linux x86_64 fixture only'; exit 1; }
test "$(git rev-parse HEAD^)" = 90c382656b1f5a05de48ebd42cd2f5cac8e188cd
head="$(git rev-parse HEAD)"
printf 'NATIVE_HARNESS_HEAD=%s\n' "$head"
src="$PWD/tools/perf-language-layout"
test "$(git hash-object --no-filters "$src/README.md")" = b1fc112d448bd9f83937975f9ae0a8785ed34fbc
test "$(git hash-object --no-filters "$src/cpp.cpp")" = b4ca6ff72bcbd3e6b43d4f93dbe7c253a94b78e8
test "$(git hash-object --no-filters "$src/rust.rs")" = f54dc54e6efc5821227be3320246254af9d333c2
test "$(git hash-object --no-filters "$src/zig.zig")" = 385ae2f6549480417cf0d2e5115c10dd5908605f
for tool in git mktemp cp sha256sum wc; do
    command -v "$tool" >/dev/null || { echo "UNAVAILABLE: $tool"; exit 1; }
done
test -x /usr/bin/timeout && test -x /usr/bin/python3.14 || { echo 'UNAVAILABLE: bounded harness tools'; exit 1; }
work="$(mktemp -d "$HOME/language-layout.XXXXXX")"
cp "$src/README.md" "$src/cpp.cpp" "$src/rust.rs" "$src/zig.zig" "$work/"
cd "$work"
echo "Private scratch: $work"
test "$(git hash-object --no-filters README.md)" = b1fc112d448bd9f83937975f9ae0a8785ed34fbc
test "$(git hash-object --no-filters cpp.cpp)" = b4ca6ff72bcbd3e6b43d4f93dbe7c253a94b78e8
test "$(git hash-object --no-filters rust.rs)" = f54dc54e6efc5821227be3320246254af9d333c2
test "$(git hash-object --no-filters zig.zig)" = 385ae2f6549480417cf0d2e5115c10dd5908605f
# Do not use any package manager, fetch toolchains, change defaults, or inherit compiler/loader settings.
set +e
/usr/bin/env -i PATH=/usr/bin:/bin HOME="$HOME" LANG=C LC_ALL=C \
    ZIG_GLOBAL_CACHE_DIR="$work/zig-global" ZIG_LOCAL_CACHE_DIR="$work/zig-local" \
    /usr/bin/timeout -k 5s 900s /usr/bin/python3.14 -I -B -u - "$head" <<'PY'
import csv, hashlib, os, pathlib, platform, random, re, stat, statistics, subprocess, sys, time
from itertools import product

# All expected checksums independently reproduced by two workers.
G={100:(14712,448,12928109657655376808,28672,15519352299029823397),
   1000:(146976,4437,7418770601044235356,283968,16301671671870042725),
   10000:(1470048,44371,10051033201140454415,2839744,18431296437176584741)}
class ParityError(RuntimeError): pass
deadline=time.monotonic()+840
R=random.Random(20261224)
if platform.system()!="Linux" or platform.machine()!="x86_64": raise SystemExit("UNAVAILABLE platform")
if len(sys.argv)!=2 or not re.fullmatch(r"[0-9a-f]{40}",sys.argv[1]): raise SystemExit("Wrong exact head argument")
print("PIN",sys.argv[1],"SOURCE_COMPAT_PARENT","90c382656b1f5a05de48ebd42cd2f5cac8e188cd",
      "HISTORICAL_CORPUS","32bc5ad722b72c894e323b8d77b7d7ec17a40e3d",
      platform.system(),platform.machine(),"python",platform.python_version(),flush=True)
# Exact minimal environment. Root clears inherited environment before launching even the shell.
ENV={"PATH":"/usr/bin:/bin","HOME":os.environ["HOME"],"LANG":"C","LC_ALL":"C",
     "ZIG_GLOBAL_CACHE_DIR":str(pathlib.Path.cwd()/"zig-global"),"ZIG_LOCAL_CACHE_DIR":str(pathlib.Path.cwd()/"zig-local")}
if dict(os.environ)!=ENV or not pathlib.Path(ENV["HOME"]).is_absolute() or not sys.flags.isolated or not sys.flags.dont_write_bytecode:
    raise SystemExit("UNAVAILABLE: noncanonical interpreter environment")
def digest(path):
    h=hashlib.sha256()
    with open(path,"rb") as f:
        for b in iter(lambda:f.read(1<<20),b""): h.update(b)
    return h.hexdigest()
SOURCE_BLOBS={"README.md":"b1fc112d448bd9f83937975f9ae0a8785ed34fbc",
              "cpp.cpp":"b4ca6ff72bcbd3e6b43d4f93dbe7c253a94b78e8",
              "rust.rs":"f54dc54e6efc5821227be3320246254af9d333c2",
              "zig.zig":"385ae2f6549480417cf0d2e5115c10dd5908605f"}
def verify_sources():
    for name,sha in SOURCE_BLOBS.items():
        p=pathlib.Path(name)
        if not p.is_file() or p.is_symlink() or p.stat().st_size>65536:
            raise ParityError("nonregular/oversize fixture source "+name)
        data=p.read_bytes()
        actual=hashlib.sha1(b"blob "+str(len(data)).encode("ascii")+bytes([0])+data).hexdigest()
        if actual!=sha: raise ParityError("fixture source drift "+name)
def local_binary(exe,expected_hash=None,expected_size=None):
    p=pathlib.Path(exe)
    if not p.is_absolute(): raise RuntimeError("nonabsolute tool")
    q=p.resolve(strict=True); st=q.stat()
    if q!=p or not stat.S_ISREG(st.st_mode) or not os.access(q,os.X_OK) or st.st_uid!=0 or st.st_mode&0o7022:
        raise RuntimeError("unverified canonical tool "+exe)
    if expected_size is not None and st.st_size!=expected_size:
        raise RuntimeError("tool size drift "+exe)
    with q.open("rb") as f: h=f.read(20)
    if len(h)<20 or h[:4]!=bytes.fromhex("7f454c46") or h[4:6]!=bytes.fromhex("0201") or int.from_bytes(h[18:20],"little")!=62:
        raise RuntimeError("unexpected ELF header "+exe)
    sha=digest(q)
    if expected_hash is not None and sha!=expected_hash:
        raise RuntimeError("tool digest drift "+exe)
    return str(q),sha
if pathlib.Path(sys.executable).resolve(strict=True)!=pathlib.Path("/usr/bin/python3.14") or platform.python_version()!="3.14.10":
    raise SystemExit("UNAVAILABLE: interpreter identity")
print("LOCAL_INTERPRETER",local_binary("/usr/bin/python3.14","2f02aa4f93265e0ad19d8ffaaef9703d515921c14474a451b8e2d83c583ca233",14424))
print("LOCAL_TIMEOUT",local_binary("/usr/bin/timeout"))
def bounded(args,seconds):
    remaining=int(deadline-time.monotonic())
    if remaining<seconds+5: raise TimeoutError("overall benchmark budget")
    try:
        p=subprocess.run(["/usr/bin/timeout","-k","2s",str(seconds),*map(str,args)],
          stdout=subprocess.PIPE,stderr=subprocess.PIPE,timeout=seconds+4,env=ENV)
    except subprocess.TimeoutExpired:
        print("SUBPROCESS_TIMEOUT",args[0],seconds,"stop whole run")
        raise SystemExit(124)
    if p.returncode in (124,137):
        print("SUBPROCESS_TIMEOUT",args[0],p.returncode,repr((p.stderr or p.stdout)[-1200:]),"stop whole run")
        raise SystemExit(p.returncode)
    if p.returncode:
        raise RuntimeError(f"exit {p.returncode}: {(p.stderr or p.stdout)[-1200:]!r}")
    return p.stdout,p.stderr

# Exactly the original run174 trusted local compiler paths, versions, digests and flags.
compilers={
 "cpp":("/usr/bin/c++","f04191f6a7b2cd7d9a62e1745872b8a6088791e5af6955488c69c9b2c4668bc9",
        ["-std=c++20","-O3","-DNDEBUG","-march=x86-64","cpp.cpp","-o","bench-cpp"],["--version"],
        "c++ (GCC) 16.2.1 20260810"),
 "rust":("/usr/bin/rustc","cabd1b73ceefae42b7e5d4ef6c7d8ad61ccef54130ea54895266ddf29f1978cb",
         ["--edition=2021","-C","opt-level=3","-C","target-cpu=x86-64","rust.rs","-o","bench-rust"],["-vV"],
         "rustc 1.100.1 (20ddd0171 2026-11-25) (Arch Linux rust 1:1.100.1-2)"),
 "zig":("/usr/bin/zig","d0245d88934e8e0f377d955b395f8483db0f45d3efd8711d5709afc439989bc5",
        ["build-exe","zig.zig","-O","ReleaseSafe","-target","x86_64-linux-gnu","-mcpu","baseline","-lc","-femit-bin=bench-zig"],["version"],
        "0.17.1")}
columns=["kind","block","language","layout","N","rounds","warm_hits","warm_hash","hits","hash","build_ns","scan_ns","stride","payload","max_rss_KiB"]
with open("raw.csv","x",newline="") as f: csv.writer(f).writerow(columns)
verify_sources()
# All three must exist and match before compiling any arm; never invoke a proxy, substitute tool, or installer.
for lang,(exe,sha,flags,version,first) in compilers.items():
    try:
        local=local_binary(exe,sha)
        print("LOCAL_COMPILER",lang,local)
        out,err=bounded([exe,*version],10)
        version_text=out.decode("ascii",errors="strict")
        lines=version_text.splitlines()
        if err or not lines or lines[0]!=first:
            raise RuntimeError("version receipt mismatch")
        if lang=="rust" and "LLVM version: 23.1.7" not in lines:
            raise RuntimeError("Rust LLVM version drift")
        print("VERSION",lang,version_text.strip())
    except Exception as e:
        raise SystemExit("UNAVAILABLE "+lang+" compiler: "+str(e))
binary_receipts={}
for lang,(exe,sha,flags,version,first) in compilers.items():
    try:
        local_binary(exe,sha)
        print("BUILD",lang,[exe,*flags])
        out,err=bounded([exe,*flags],100)
        if out or err: print("BUILD_LOG",lang,repr((out+err)[-2000:]))
        binary=pathlib.Path("bench-"+lang)
        if not binary.is_file() or binary.is_symlink() or not os.access(binary,os.X_OK):
            raise RuntimeError("missing/nonregular executable")
        binary_receipts[lang]=(binary.stat().st_size,digest(binary))
        print("BINARY",lang,*binary_receipts[lang])
    except Exception as e:
        raise SystemExit("UNAVAILABLE "+lang+" build: "+str(e))

strides={}
DECIMAL=re.compile(r"(?:0|[1-9][0-9]{0,19})",re.ASCII)
def one(lang,mode,n,kind,block):
    out,err=bounded(["./bench-"+lang,mode,str(n),"64"],25)
    # Original streams: C++/Rust stdout, Zig stderr. Exact one LF row only.
    data,other=(err,out) if lang=="zig" else (out,err)
    if other or len(data)>8192 or data.count(b"\n")!=1 or not data.endswith(b"\n") or b"\r" in data:
        raise ParityError("expected one canonical LF row on correct stream")
    try: line=data[:-1].decode("ascii",errors="strict")
    except UnicodeDecodeError as e: raise ParityError("non-ASCII row") from e
    fields=line.split(",")
    if len(fields)!=12 or fields[:4]!=[lang,mode,str(n),"64"]:
        raise ParityError("bad row identity")
    if any(DECIMAL.fullmatch(v) is None for v in fields[4:]):
        raise ParityError("noncanonical decimal field")
    warm,warmhash,hits,timedhash,build,scan,stride,payload=map(int,fields[4:])
    if any(v>0xffffffffffffffff for v in (warm,warmhash,hits,timedhash,build,scan,stride,payload)):
        raise ParityError("uint64 overflow")
    if (payload,warm,warmhash,hits,timedhash)!=G[n] or (mode=="flat" and stride!=48) or stride<=0 or build<0 or scan<=0:
        raise ParityError("golden/shape mismatch: "+line)
    prior=strides.setdefault((lang,mode),stride)
    if prior!=stride: raise ParityError("row stride drift")
    with open("raw.csv","a",newline="") as f:
        csv.writer(f).writerow([kind,block,*fields,""])
    return (build,scan)
# All 18 warm/timed golden pairs must pass before accepting timing rows.
ready=[]
for lang in compilers:
    try:
        for n,mode in product(G,["aos","flat"]): one(lang,mode,n,"golden",0)
        ready.append(lang); print("GOLDEN_PASS",lang)
    except Exception as e:
        raise SystemExit("UNAVAILABLE "+lang+" parity gate: "+str(e))
if ready!=["cpp","rust","zig"]: raise SystemExit("All three language arms are required")
arms=list(product(ready,["aos","flat"]))
expected={(lang,mode,n) for lang,mode in arms for n in G}
if len(expected)!=18: raise SystemExit("Wrong number of comparison cells")
# Exactly 12 balanced blocks, all three languages, full grid. Timing only; no GNU time or HWM run.
warm={}; completed=0
for block in range(1,13):
    block_results={}
    order=list(product(G,arms));R.shuffle(order)
    try:
        for n,(lang,mode) in order:
            key=(lang,mode,n)
            if key in block_results: raise ParityError("duplicate cell in block")
            block_results[key]=one(lang,mode,n,"timing",block)
    except ParityError as e:
        raise SystemExit("INVALID TIMING PARITY; no comparison: "+str(e))
    except Exception as e:
        raise SystemExit("INCOMPLETE timing block "+str(block)+"; no comparison: "+str(e))
    if set(block_results)!=expected: raise SystemExit("Incomplete block; no comparison")
    for key,value in block_results.items(): warm.setdefault(key,[]).append(value)
    completed=block
    print("COMPLETE_TIMING_BLOCK",block)
if completed!=12 or set(warm)!=expected or any(len(v)!=12 for v in warm.values()):
    raise SystemExit("INCOMPLETE timing grid; no comparison")
# Validate immutable inputs again and exact row/file counts before summaries.
verify_sources()
for lang,(exe,sha,flags,version,first) in compilers.items():
    local_binary(exe,sha)
    binary=pathlib.Path("bench-"+lang)
    if not binary.is_file() or binary.is_symlink() or (binary.stat().st_size,digest(binary))!=binary_receipts[lang]:
        raise SystemExit("fixture binary drift; no comparison")
if sum(map(len,warm.values()))!=216: raise SystemExit("Wrong timing row count")
with open("raw.csv","rb") as f:
    raw=f.read(65537)
if len(raw)>65536 or raw.count(b"\n")!=235 or not raw.endswith(b"\n"):
    raise SystemExit("Wrong raw receipt line count; no comparison")
print("BALANCED_COUNTS timing_blocks",completed,"arms_per_block",len(expected),
      "golden_rows",18,"timing_rows_used",216,"hwm_samples",0)
for lang,mode,n in sorted(warm):
    x=warm[(lang,mode,n)]
    scans=[v[1] for v in x]; builds=[v[0] for v in x]
    q=statistics.quantiles(scans,n=4,method="inclusive")
    print("SUMMARY",lang,mode,n,"samples",len(x),"build_median_ns",statistics.median(builds),
          "scan_median_ns",statistics.median(scans),"scan_IQR",q[0],q[2],"scan_min_max",min(scans),max(scans))
for lang in ready:
    for n in G:
        a=warm[(lang,"aos",n)]; b=warm[(lang,"flat",n)]
        diffs=[x[1]-y[1] for x,y in zip(a,b)]
        print("PAIRED_AOS_OVER_FLAT",lang,n,"blocks",12,"scan_ratio_median",statistics.median(x[1]/y[1] for x,y in zip(a,b)),
              "scan_saved_median_ns",statistics.median(diffs),"wins_ties_losses",
              sum(d>0 for d in diffs),sum(d==0 for d in diffs),sum(d<0 for d in diffs))
for n in G:
    a=warm[("cpp","flat",n)]
    for lang in ("rust","zig"):
        b=warm[(lang,"flat",n)]
        diffs=[x[1]-y[1] for x,y in zip(a,b)]
        print("PAIRED_CPP_FLAT_OVER",lang,n,"blocks",12,"scan_ratio_median",statistics.median(x[1]/y[1] for x,y in zip(a,b)),
              "scan_saved_median_ns",statistics.median(diffs),"wins_ties_losses",
              sum(d>0 for d in diffs),sum(d==0 for d in diffs),sum(d<0 for d in diffs))
print("Timing only; no HWM, p99, GPU, native DE or PSS claim.")
PY
rc=$?
set -e
# Preserve original timeout/nonzero exit; raw evidence remains even on incomplete runs.
printf 'LANGUAGE_JOB_EXIT=%s private_scratch=%s\n' "$rc" "$work"
if test -f raw.csv; then
    rows=$(wc -l < raw.csv) || rows=0
    bytes=$(wc -c < raw.csv) || bytes=0
    printf 'RAW_CSV=%s/raw.csv rows_including_header=%s bytes=%s\n' "$work" "$rows" "$bytes"
    if test "$rc" -eq 0 && test "$rows" -ne 235; then echo 'RAW_CSV_ROW_COUNT_INVALID'; rc=1; fi
    if ! sha256sum raw.csv; then printf 'RAW_CSV_HASH_UNAVAILABLE\n'; test "$rc" -ne 0 || rc=1; fi
else
    printf 'RAW_CSV_UNAVAILABLE\n'; test "$rc" -ne 0 || rc=1
fi
# Do not remove scratch or retry silently. Root must record scope terminal/empty before next job.
printf 'LANGUAGE_FINAL_EXIT=%s\n' "$rc"
exit "$rc"
