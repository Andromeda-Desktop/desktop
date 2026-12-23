#!/usr/bin/env python3
import csv, hashlib, io, os, pathlib, platform, random, re, resource, signal, stat, statistics, subprocess, sys, tempfile, time

G={100:(14712,448,12928109657655376808,28672,15519352299029823397),
   1000:(146976,4437,7418770601044235356,283968,16301671671870042725),
   10000:(1470048,44371,10051033201140454415,2839744,18431296437176584741)}
RECEIPTS={
 "bench-cpp":(26328,"6d323a1891925d33a1937354cb657c7abde1684971419d623876693104572235"),
 "bench-rust":(470768,"119757f196e27f2571a68f427a012233a8a58ca961f73d6b99e87139a024b4ff"),
 "raw.csv":(17179,"496f1b29d8f728ce9e4bf0a5a6ace1ba77cbb723ee4e4981c1b282e6016bbc29")}
LANGS=("cpp","rust"); MODES=("aos","flat")
class ParityError(RuntimeError): pass
class ScopeError(RuntimeError): pass
class BudgetBeforeLaunch(RuntimeError): pass
class ChildDeadline(RuntimeError): pass
class StopRequested(RuntimeError): pass
STOP_SIGNAL=0
def request_stop(signum,frame):
    global STOP_SIGNAL
    if not STOP_SIGNAL: STOP_SIGNAL=signum
def check_stop():
    if STOP_SIGNAL: raise StopRequested("stop requested")
signal.signal(signal.SIGTERM,request_stop)
signal.signal(signal.SIGINT,request_stop)
if platform.system()!="Linux" or platform.machine()!="x86_64" or not hasattr(os,"wait4"):
    raise SystemExit("UNAVAILABLE: exact Linux x86_64 wait4 required")
if not sys.flags.isolated or not sys.flags.dont_write_bytecode:
    raise SystemExit("UNAVAILABLE: clean isolated interpreter required")
home=os.environ.get("HOME","")
ENV={"PATH":"/usr/bin:/bin","HOME":home,"LANG":"C","LC_ALL":"C"}
if dict(os.environ)!=ENV or not pathlib.Path(home).is_absolute():
    raise SystemExit("UNAVAILABLE: noncanonical interpreter environment")
interp=pathlib.Path(sys.executable).resolve(strict=True)
st=interp.stat()
if (interp!=pathlib.Path("/usr/bin/python3.14") or platform.python_version()!="3.14.10"
    or not stat.S_ISREG(st.st_mode) or st.st_uid!=0 or st.st_mode&0o022 or st.st_size!=14424
    or not os.access(interp,os.X_OK)):
    raise SystemExit("UNAVAILABLE: interpreter identity")
with interp.open("rb") as f:
    if hashlib.sha256(f.read(14425)).hexdigest()!="2f02aa4f93265e0ad19d8ffaaef9703d515921c14474a451b8e2d83c583ca233":
        raise SystemExit("UNAVAILABLE: interpreter digest")
BASE=pathlib.Path(home)/"language-layout.UxGMkm"
os.umask(0o077)
st=os.lstat(BASE)
if not stat.S_ISDIR(st.st_mode) or st.st_uid!=os.getuid() or st.st_mode&0o077:
    raise SystemExit("private retained scratch identity mismatch")
def check_file(name,collect=False):
    path=BASE/name
    fd=os.open(path,os.O_RDONLY|os.O_NOFOLLOW)
    with os.fdopen(fd,"rb") as f:
        st=os.fstat(f.fileno())
        expect_size,expect_hash=RECEIPTS[name]
        if (not stat.S_ISREG(st.st_mode) or st.st_uid!=os.getuid()
            or st.st_mode&0o022 or st.st_size!=expect_size
            or (name.startswith("bench-") and not st.st_mode&0o100)):
            raise ParityError("retained file metadata mismatch: "+name)
        h=hashlib.sha256(); collected=[]; count=0
        while True:
            chunk=f.read(65536)
            if not chunk: break
            count+=len(chunk); h.update(chunk)
            if collect: collected.append(chunk)
        if count!=expect_size or h.hexdigest()!=expect_hash:
            raise ParityError("retained file digest mismatch: "+name)
        return b"".join(collected) if collect else None
DECIMAL=re.compile(r"(?:0|[1-9][0-9]{0,19})",re.ASCII)
def parse_values(fields):
    if len(fields)!=12: raise ParityError("CSV field count")
    lang,mode,n_s,r_s=fields[:4]
    if lang not in LANGS or mode not in MODES or r_s!="64":
        raise ParityError("language/layout/rounds")
    if any(DECIMAL.fullmatch(x) is None for x in fields[2:]):
        raise ParityError("noncanonical decimal value")
    n,rounds,warm,warmhash,hits,timedhash,build,scan,stride,payload=map(int,fields[2:])
    if n not in G or (payload,warm,warmhash,hits,timedhash)!=G[n]:
        raise ParityError("golden mismatch")
    if stride<=0 or (mode=="flat" and stride!=48) or scan<=0 or build<0:
        raise ParityError("shape/timing mismatch")
    return lang,mode,n,stride
check_stop()
for lang in LANGS: check_file("bench-"+lang)
old_raw=check_file("raw.csv",True)
if old_raw.count(b"\n")!=157 or not old_raw.endswith(b"\n"):
    raise ParityError("old receipt line count")
raw=old_raw.decode("ascii",errors="strict")
columns=["kind","block","language","layout","N","rounds","warm_hits","warm_hash","hits","hash","build_ns","scan_ns","stride","payload","max_rss_KiB"]
reader=csv.reader(io.StringIO(raw,newline=""),strict=True)
if next(reader)!=columns: raise ParityError("old receipt header")
seen=set(); strides={}
for row in reader:
    if len(row)!=15 or row[14]!="": raise ParityError("old row shape/HWM already present")
    kind,block=row[:2]; lang,mode,n,stride=parse_values(row[2:14])
    if not ((kind=="golden" and block=="0") or
            (kind=="timing" and block in map(str,range(1,13)))):
        raise ParityError("old phase")
    key=(kind,int(block),lang,mode,n)
    if key in seen: raise ParityError("old duplicated row")
    seen.add(key)
    if strides.setdefault((lang,mode),stride)!=stride: raise ParityError("old unstable stride")
arms=[(lang,mode,n) for lang in LANGS for mode in MODES for n in G]
expect={("golden",0,*a) for a in arms}|{("timing",b,*a) for b in range(1,13) for a in arms}
if len(seen)!=156 or seen!=expect: raise ParityError("old balanced receipt count")
check_stop()
# New private evidence directory only; never overwrite run174 files.
OUT=pathlib.Path(tempfile.mkdtemp(prefix="hwm-review.",dir=BASE))
print("HWM_PRIVATE_STAGE",OUT,flush=True)
deadline=time.monotonic()+240
rng=random.Random(20261224)
out_csv=OUT/"hwm.csv"
with out_csv.open("x",newline="") as f: csv.writer(f).writerow(columns)
# Reap exactly the direct child, without Popen's waitpid paths.
def reap_once(child):
    try:
        pid,status,usage=os.wait4(child.pid,os.WNOHANG)
    except InterruptedError:
        return None
    except ChildProcessError as e:
        # Ownership no longer guaranteed after someone else reaps: never signal.
        child.returncode=-1  # destructor bookkeeping only; not exit evidence
        raise ScopeError("wait4 lost exact child; hold scope") from e
    if pid==0: return None
    if pid!=child.pid or not (os.WIFEXITED(status) or os.WIFSIGNALED(status)):
        child.returncode=-1
        raise ScopeError("wait4 wrong identity/status; hold scope")
    # Bookkeeping before any stop/deadline check; no async throwing signal handler.
    child.returncode=os.waitstatus_to_exitcode(status)
    return child.returncode,usage
def reap_until(child,end,interruptible=True):
    while True:
        if interruptible: check_stop()
        result=reap_once(child)
        if result is not None:
            if interruptible:
                check_stop()
                if time.monotonic()>end:
                    raise ChildDeadline("termination not observed within deadline")
            return result
        remain=end-time.monotonic()
        if remain<=0: return None
        time.sleep(min(0.020,remain))
def cleanup(child):
    if child.returncode is not None: return
    if reap_once(child) is not None: return
    # Exact direct unreaped child, this single owner waits; no PID reuse before reap.
    for sig,grace in ((signal.SIGTERM,1.0),(signal.SIGKILL,2.0)):
        try: os.kill(child.pid,sig)
        except ProcessLookupError: pass
        if reap_until(child,time.monotonic()+grace,interruptible=False) is not None: return
    raise ScopeError("owned child not reaped by bounded cleanup; no further jobs")
def read_small(path):
    with path.open("rb") as f: data=f.read(8193)
    if len(data)>8192: raise ParityError("fixture output unexpectedly large")
    return data
def one(block,lang,mode,n):
    check_stop()
    if deadline-time.monotonic()<29:
        raise BudgetBeforeLaunch("overall budget before launch")
    token=f"{block}-{lang}-{mode}-{n}"
    stdout=OUT/(token+".stdout"); stderr=OUT/(token+".stderr")
    child=None
    with stdout.open("xb",buffering=0) as out, stderr.open("xb",buffering=0) as err:
        try:
            check_stop()
            executable=str(BASE/("bench-"+lang))
            # Start deadline before spawning, not after startup.
            start=time.monotonic()
            if deadline-start<29: raise BudgetBeforeLaunch("overall budget immediately before launch")
            end=min(start+25,deadline-4)
            child=subprocess.Popen([executable,mode,str(n),"64"],stdin=subprocess.DEVNULL,
                        stdout=out,stderr=err,close_fds=True,start_new_session=False,cwd=BASE,env=ENV)
            # Child identity now retained; flag checked after spawn bookkeeping.
            check_stop()
            result=reap_until(child,end)
            if result is None: raise ChildDeadline("actual child deadline")
            status,usage=result
            if status!=0: raise ParityError("fixture nonzero "+str(status))
        finally:
            if child is not None and child.returncode is None: cleanup(child)
    check_stop()
    data=read_small(stdout)
    if read_small(stderr)!=b"" or data.count(b"\n")!=1 or not data.endswith(b"\n") or b"\r" in data:
        raise ParityError("expected one LF-terminated stdout row and empty stderr")
    line=data[:-1].decode("ascii",errors="strict")
    fields=next(csv.reader([line],strict=True))
    if ",".join(fields)!=line: raise ParityError("noncanonical CSV row")
    actual=parse_values(fields)
    if actual!=(lang,mode,n,strides[(lang,mode)]):
        raise ParityError("different arm/stride")
    hwm=int(usage.ru_maxrss)
    if hwm<=0: raise RuntimeError("HWM unavailable or unsupported")
    with out_csv.open("a",newline="") as f:
        csv.writer(f).writerow(["hwm",block,*fields,hwm])
    return hwm
samples={a:[] for a in arms}; completed=0; rc=0; reason="complete"
try:
    for block in range(1,4):
        check_stop()
        order=list(arms); rng.shuffle(order); values={}
        print("HWM_BLOCK_PARENT_CONTEXT",block,"parent_lifetime_maxrss_KiB",
              resource.getrusage(resource.RUSAGE_SELF).ru_maxrss,flush=True)
        try:
            for a in order: values[a]=one(block,*a)
        except BudgetBeforeLaunch:
            print("HWM_BLOCK_NOT_USED",block,"budget before launch",flush=True)
            reason="budget_before_launch"
            break
        if len(values)!=len(arms): raise ScopeError("incomplete block bookkeeping")
        for a,v in values.items(): samples[a].append(v)
        completed=block; print("HWM_COMPLETE_BLOCK",block,flush=True)
    check_stop()
    if completed==0:
        rc=1; reason="no complete block"
except ChildDeadline as e:
    rc=124; reason=str(e)
except StopRequested:
    rc=128+STOP_SIGNAL; reason="stop requested"
except ScopeError as e:
    rc=125; reason=str(e)
except Exception as e:
    rc=1; reason=type(e).__name__+": "+str(e)
finally:
    # Retained originals verified even after failed/partial run; never mask deadline status.
    try:
        for lang in LANGS: check_file("bench-"+lang)
        check_file("raw.csv")
    except Exception as e:
        reason+="; retained receipt: "+type(e).__name__
        if rc==0: rc=1
    if STOP_SIGNAL and rc==0:
        rc=128+STOP_SIGNAL; reason="stop requested"
    try:
        with out_csv.open("rb") as f: b=f.read(32769)
        if len(b)>32768: raise ParityError("unexpected HWM receipt length")
        if not b.endswith(b"\n") or not (1+12*completed<=b.count(b"\n")<=37):
            reason+="; HWM receipt line count"
            if rc==0: rc=1
        # Exact digest is returned even if the receipt is marked invalid.
        print("HWM_RAW",out_csv,"lines",b.count(b"\n"),"bytes",len(b),"sha256",hashlib.sha256(b).hexdigest(),
              "complete_blocks",completed,"invalid",rc!=0,"exit",rc,"reason",reason,flush=True)
    except Exception as e:
        print("HWM_RAW_UNAVAILABLE",type(e).__name__,flush=True)
        if rc==0: rc=1
if rc!=0:
    print("HWM_COMPARISON_INVALID",rc,reason,flush=True)
    raise SystemExit(rc)
print("HWM_COMPLETE_BALANCED_BLOCKS",completed,flush=True)
for a in arms:
    v=samples[a]; print("HWM_SUMMARY",*a,"n",len(v),"median_KiB",statistics.median(v),
                       "min_KiB",min(v),"max_KiB",max(v),flush=True)
for lang in LANGS:
    for n in G:
        aos=samples[(lang,"aos",n)]; flat=samples[(lang,"flat",n)]
        print("HWM_PAIRED_AOS_MINUS_FLAT_KiB",lang,n,"n",completed,
              "median",statistics.median(a-b for a,b in zip(aos,flat)),flush=True)
print("Whole-process lifetime max RSS only; launch/pre-exec floor and runtime libraries included; not PSS or heap.",flush=True)
if completed<3:
    print("PROVISIONAL: fewer than 3 complete HWM blocks",flush=True)
if STOP_SIGNAL:
    print("HWM_STOP_AFTER_COMPARISON",STOP_SIGNAL,flush=True)
    raise SystemExit(128+STOP_SIGNAL)
