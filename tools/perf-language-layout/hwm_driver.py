#!/usr/bin/env python3
import csv, hashlib, io, os, pathlib, platform, random, re, resource, signal, stat, statistics, subprocess, sys, tempfile, time

G={100:(14712,448,12928109657655376808,28672,15519352299029823397),
   1000:(146976,4437,7418770601044235356,283968,16301671671870042725),
   10000:(1470048,44371,10051033201140454415,2839744,18431296437176584741)}
RECEIPTS={
 "bench-cpp":(26328,"6d323a1891925d33a1937354cb657c7abde1684971419d623876693104572235"),
 "bench-rust":(470768,"119757f196e27f2571a68f427a012233a8a58ca961f73d6b99e87139a024b4ff"),
 "bench-zig":(3862280,"88a71cf4e8d13cfae9f22e750bb347f73a0e7b2446c8be1b5b14107dc4020e5a"),
 "raw.csv":(25634,"f5df334525fffd0a46ae0d40f8355e915c0d700c1707a8912285b617c2511057")}
LANGS=("cpp","rust","zig"); MODES=("aos","flat")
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
signal.signal(signal.SIGCHLD,signal.SIG_DFL)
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
BASE=pathlib.Path(home)/"language-layout.elMJAY"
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
    if stride<=0 or (mode=="flat" and stride!=48) or (lang=="zig" and mode=="aos" and stride!=96) or scan<=0 or build<0:
        raise ParityError("shape/timing mismatch")
    return lang,mode,n,stride
check_stop()
for lang in LANGS: check_file("bench-"+lang)
old_raw=check_file("raw.csv",True)
if old_raw.count(b"\n")!=235 or not old_raw.endswith(b"\n"):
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
if len(seen)!=234 or seen!=expect: raise ParityError("old balanced receipt count")
check_stop()

# Externally built in a fresh private 0700 stage by the root's reviewed toolchain.
# Arguments bind the exact newly built helper/control outputs to this invocation.
# stage token, helper size/hash, control size/hash; never arbitrary executables.
if len(sys.argv)!=6:
    raise SystemExit("usage: hwm_driver.py native-hwm-TOKEN HELPER_SIZE HELPER_SHA CONTROL_SIZE CONTROL_SHA")
stage,hs,hh,cs,ch=sys.argv[1:]
if not re.fullmatch(r"native-hwm-[A-Za-z0-9_-]{1,37}",stage,flags=re.ASCII):
    raise SystemExit("invalid stage token")
if any(not DECIMAL.fullmatch(x) or not 20<=int(x)<=1048576 for x in (hs,cs)):
    raise SystemExit("invalid helper/control size")
if any(not re.fullmatch(r"[0-9a-f]{64}",x,flags=re.ASCII) for x in (hh,ch)):
    raise SystemExit("invalid helper/control digest")
OUT=BASE/stage
def private_dir(path):
    st=os.lstat(path)
    if not stat.S_ISDIR(st.st_mode) or st.st_uid!=os.getuid() or st.st_mode&0o077:
        raise ParityError("invalid private directory")
private_dir(OUT)
if {p.name for p in OUT.iterdir()}!={"hwm-supervisor","bench-control"}:
    raise SystemExit("stage must contain only freshly built helper/control")
# Identity includes mode, mtime/ctime to detect ordinary replacement/edits besides SHA.
def identity(path,receipt,exe=True):
    fd=os.open(path,os.O_RDONLY|os.O_NOFOLLOW|os.O_CLOEXEC)
    with os.fdopen(fd,"rb") as f:
        st=os.fstat(f.fileno())
        size,digest=receipt
        if (not stat.S_ISREG(st.st_mode) or st.st_uid!=os.getuid()
            or st.st_mode&(0o022|stat.S_ISUID|stat.S_ISGID) or st.st_size!=size
            or (exe and not st.st_mode&0o100)):
            raise ParityError("input file metadata")
        data=f.read(size+1)
        if len(data)!=size or hashlib.sha256(data).hexdigest()!=digest:
            raise ParityError("input file digest")
        end=os.fstat(f.fileno())
        def stamp(s):
            return (s.st_dev,s.st_ino,s.st_size,s.st_mode,s.st_uid,s.st_mtime_ns,s.st_ctime_ns)
        if stamp(st)!=stamp(end) or stamp(st)!=stamp(os.lstat(path)):
            raise ParityError("input file changed during receipt")
        if exe and (len(data)<20 or data[:6]!=b"\x7fELF\x02\x01" or
                   data[16:20] not in (b"\x02\x00\x3e\x00",b"\x03\x00\x3e\x00")):
            raise ParityError("input not Linux x86_64 ELF executable")
        return stamp(st)
files={"cpp":(BASE/"bench-cpp",RECEIPTS["bench-cpp"],True),
       "rust":(BASE/"bench-rust",RECEIPTS["bench-rust"],True),
       "zig":(BASE/"bench-zig",RECEIPTS["bench-zig"],True),
       "raw":(BASE/"raw.csv",RECEIPTS["raw.csv"],False),
       "control":(OUT/"bench-control",(int(cs),ch),True),
       "helper":(OUT/"hwm-supervisor",(int(hs),hh),True)}
initial={k:identity(*v) for k,v in files.items()}
def verify_inputs():
    private_dir(BASE); private_dir(OUT)
    for k,v in files.items():
        if identity(*v)!=initial[k]: raise ParityError("input identity changed: "+k)
print("NATIVE_HWM_STAGE",OUT,flush=True)
for k,v in files.items():
    print("NATIVE_HWM_INPUT",k,*v[1],*initial[k][:3],flush=True)
# Hard cap dedicated to measurements only. Reserve final control pair in full.
deadline=time.monotonic()+240
rng=random.Random(20261224)
out_csv=OUT/"native-hwm.csv"
columns=["phase","block","language","layout","N","rounds","warm_hits","warm_hash","hits","hash",
         "build_ns","scan_ns","stride","payload","max_rss_KiB","supervisor_current_rss_KiB",
         "supervisor_lifetime_maxrss_KiB","exe_dev","exe_ino","exe_size"]
with out_csv.open("x",newline="") as f: csv.writer(f,lineterminator="\n").writerow(columns)
count=0
# Python owns supervisor only. No guessed descendant PID, broad scan or process group signal.
def reap_helper(child):
    try: pid,status=os.waitpid(child.pid,os.WNOHANG)
    except InterruptedError: return None
    except ChildProcessError as e:
        child.returncode=-1
        raise ScopeError("supervisor ownership lost; hold scope") from e
    if pid==0: return None
    if pid!=child.pid or not (os.WIFEXITED(status) or os.WIFSIGNALED(status)):
        child.returncode=-1
        raise ScopeError("supervisor wait status/identity; hold scope")
    child.returncode=os.waitstatus_to_exitcode(status)
    return child.returncode
def wait_helper(child,end,interruptible):
    while True:
        if interruptible: check_stop()
        rc=reap_helper(child)
        if rc is not None: return rc
        remain=end-time.monotonic()
        if remain<=0: return None
        time.sleep(min(0.020,remain))
def terminate_helper(child):
    if child.returncode is not None: return
    if reap_helper(child) is not None: return
    # TERM lets supervisor clean up its own direct child. No KILL of helper or hidden child.
    try: os.kill(child.pid,signal.SIGTERM)
    except ProcessLookupError: pass
    if wait_helper(child,time.monotonic()+5,False) is None:
        raise ScopeError("supervisor cleanup unconfirmed; hold exact hub scope")
def read_small(path):
    fd=os.open(path,os.O_RDONLY|os.O_NOFOLLOW|os.O_CLOEXEC)
    with os.fdopen(fd,"rb") as f:
        st=os.fstat(f.fileno())
        if not stat.S_ISREG(st.st_mode) or st.st_uid!=os.getuid() or st.st_mode&0o077:
            raise ParityError("output identity mismatch")
        data=f.read(8193)
        if len(data)>8192: raise ParityError("fixture output too large")
        return data
def exact_row(data):
    if data.count(b"\n")!=1 or not data.endswith(b"\n") or b"\r" in data:
        raise ParityError("expected exactly one LF row")
    line=data[:-1].decode("ascii",errors="strict")
    fields=next(csv.reader([line],strict=True))
    if ",".join(fields)!=line: raise ParityError("noncanonical CSV")
    return fields
def parse_supervisor_receipt(path,status,target):
    fields=exact_row(read_small(path/"helper.stdout"))
    if len(fields)!=9 or fields[0]!="SUPERVISOR_HWM":
        raise ParityError("supervisor receipt shape")
    for i,s in enumerate(fields[1:]):
        if i in (3,4) and s=="-1": continue
        if DECIMAL.fullmatch(s) is None: raise ParityError("supervisor canonical numeric receipt")
    rc,childcode,hwm,current,parent,dev,ino,size=map(int,fields[1:])
    if rc!=status or (dev,ino,size)!=target[:3]:
        raise ScopeError("supervisor receipt rc or exact executable identity mismatch; hold scope")
    return rc,childcode,(hwm,current,parent,dev,ino,size)
def supervisor_row(path,status,target):
    rc,childcode,hwm=parse_supervisor_receipt(path,status,target)
    if rc==124: raise ChildDeadline("actual fixture deadline; cleanup obtained, comparison invalid")
    if rc==125: raise ScopeError("supervisor cleanup/ownership unconfirmed; hold scope")
    if rc!=0 or childcode!=0 or hwm[0]<=0:
        raise ParityError("supervisor/fixture unsuccessful or HWM unavailable")
    return hwm
def one(phase,block,lang,mode,n,reserve=0):
    global count
    check_stop()
    if deadline-time.monotonic()<40+reserve:
        raise BudgetBeforeLaunch("measurement budget before launch")
    verify_inputs()
    target=initial[lang]
    trial=OUT/f"{phase}-{block}-{lang}-{mode}-{n}"
    trial.mkdir(mode=0o700)
    private_dir(trial)
    ap=[str(files["helper"][0]),stage,trial.name,lang,mode,str(n),*map(str,target[:3])]
    child=None; status=None; abnormal=None
    with (trial/"helper.stdout").open("xb",buffering=0) as out, (trial/"helper.stderr").open("xb",buffering=0) as err:
        check_stop()
        start=time.monotonic()
        if deadline-start<40+reserve: raise BudgetBeforeLaunch("measurement budget before spawn")
        try:
            child=subprocess.Popen(ap,stdin=subprocess.DEVNULL,stdout=out,stderr=err,close_fds=True,
                                   start_new_session=False,cwd=BASE,env=ENV,restore_signals=True)
            status=wait_helper(child,start+35,True)
            if status is None or time.monotonic()>start+35:
                abnormal="supervisor deadline"
        except StopRequested:
            abnormal="stop requested"
        finally:
            if child is not None and child.returncode is None:
                terminate_helper(child)
    if abnormal is not None:
        # Confirm exact receipt even for stop/outer timeout. No partial arm counts.
        if child is None or child.returncode is None:
            raise ScopeError("supervisor terminal receipt unavailable; hold scope")
        # A completed status0 receipt during timeout race is still invalid, not success.
        try:
            helper_rc,child_rc,_=parse_supervisor_receipt(trial,child.returncode,target)
            if helper_rc not in (0,124,130,143) or (helper_rc==0 and child_rc!=0):
                raise ScopeError("supervisor stop/timeout receipt not confirmed; hold scope")
        except (OSError,ValueError,ParityError) as e:
            raise ScopeError("supervisor stop/timeout receipt not confirmed; hold scope") from e
        verify_inputs()
        if abnormal=="stop requested": raise StopRequested(abnormal)
        raise ChildDeadline("supervisor deadline (comparison invalid)")
    # Nonzero without valid terminal receipt is never acceptable cleanup evidence.
    if status==125 or status is None or status<0:
        raise ScopeError("supervisor terminal ownership/cleanup unconfirmed; hold scope")
    try:
        hwm=supervisor_row(trial,status,target)
    except (OSError,ValueError,ParityError) as e:
        if status!=0: raise ScopeError("supervisor nonzero without confirmed receipt; hold scope") from e
        raise
    if read_small(trial/"helper.stderr"):
        raise ParityError("unexpected supervisor stderr")
    stdout=read_small(trial/"stdout"); stderr=read_small(trial/"stderr")
    if lang=="zig":
        if stdout: raise ParityError("Zig expected empty stdout")
        data=stderr  # exact run189 Zig fixture emits its single row on stderr
    else:
        if stderr: raise ParityError("unexpected fixture stderr")
        data=stdout
    if lang=="control":
        if data!=f"control,{mode},{0 if mode=='empty' else 8388608}\n".encode("ascii"):
            raise ParityError("control mismatch")
        fields=[lang,mode,"0","","","","","","","","",str(0 if mode=="empty" else 8388608)]
    else:
        fields=exact_row(data)
        if parse_values(fields)!=(lang,mode,n,strides[(lang,mode)]):
            raise ParityError("benchmark golden/stride mismatch")
    check_stop()
    verify_inputs()
    with out_csv.open("a",newline="") as f:
        csv.writer(f,lineterminator="\n").writerow([phase,block,*fields,*hwm])
    count+=1
    return hwm[0]
pre=[]; final_pair=None; samples={a:[] for a in arms}; completed=0; reason="complete"; rc=0
def calibration(pairs):
    empties=[x[0] for x in pairs]; touched=[x[1] for x in pairs]
    return (max(empties)<=15788 and min(touched)>max(empties)
            and statistics.median(t-e for e,t in pairs)>=4096)
try:
    for b in range(1,4):
        # Alternate order to avoid systematically hotter touch observations.
        order=("empty","touch8") if b%2 else ("touch8","empty")
        v={m:one("cal",b,"control",m,0,reserve=80) for m in order}
        pre.append((v["empty"],v["touch8"]))
    if not calibration(pre):
        raise ParityError("pre-calibration floor/sensitivity not established")
    print("NATIVE_HWM_PRE_CONTROL",pre,flush=True)
    for b in range(1,4):
        order=list(arms);rng.shuffle(order);v={}
        try:
            for a in order: v[a]=one("hwm",b,*a,reserve=80)
        except BudgetBeforeLaunch:
            reason="before-launch budget; incomplete block ignored"
            break
        for a,val in v.items(): samples[a].append(val)
        completed=b
        print("NATIVE_HWM_COMPLETE_BLOCK",b,flush=True)
    # Required final pair; no final pair = no adjudicated result. Drift gate uses all controls.
    end={m:one("post",1,"control",m,0) for m in ("touch8","empty")}
    final_pair=(end["empty"],end["touch8"])
    eps=[v[0] for v in pre]; touch=[v[1] for v in pre]
    drift=(min(eps)-1024<=final_pair[0]<=max(eps)+1024
           and min(touch)-1024<=final_pair[1]<=max(touch)+1024
           and final_pair[1]-final_pair[0]>=4096)
    if not calibration(pre+[final_pair]) or not drift:
        raise ParityError("final control drift/sensitivity failed")
    if completed<3:
        reason="fewer than three complete paired blocks; provisional only"
    if not completed: raise ParityError("no complete benchmark block")
    check_stop()
except ChildDeadline as e: rc=124;reason=str(e)
except ScopeError as e: rc=125;reason=str(e)
except StopRequested: rc=128+STOP_SIGNAL;reason="stop requested"
except Exception as e: rc=1;reason=type(e).__name__+": "+str(e)
finally:
    try: verify_inputs()
    except Exception as e:
        reason+="; exact input receipt mismatch"
        if rc==0: rc=1
    if STOP_SIGNAL and rc==0: rc=128+STOP_SIGNAL;reason="stop requested"
    try:
        data=out_csv.read_bytes()
        if not data.endswith(b"\n") or data.count(b"\n")!=count+1 or not 1<=count+1<=63 or len(data)>32768:
            raise ParityError("raw line/size receipt mismatch")
        print("NATIVE_HWM_RAW",out_csv,"lines",count+1,"bytes",len(data),
              "sha256",hashlib.sha256(data).hexdigest(),"blocks",completed,
              "invalid",rc!=0,"exit",rc,"reason",reason,flush=True)
    except Exception as e:
        print("NATIVE_HWM_RAW_UNAVAILABLE",type(e).__name__,flush=True)
        if rc==0: rc=1
if rc:
    print("NATIVE_HWM_COMPARISON_INVALID",rc,reason,flush=True)
    raise SystemExit(rc)
all_controls=pre+[final_pair]
empties=[v[0] for v in all_controls]
# Resolution band is a conservative context label, not a correction/subtraction.
resolution=max(1024,max(empties)-min(empties))
print("NATIVE_HWM_CONTROL",all_controls,"empty_range_KiB",min(empties),max(empties),
      "near_floor_band_KiB",resolution,flush=True)
print("NATIVE_HWM_BALANCED_BLOCKS",completed,flush=True)
for a in arms:
    v=samples[a]
    print("NATIVE_HWM_SUMMARY",*a,"n",len(v),"median_KiB",statistics.median(v),
          "min_KiB",min(v),"max_KiB",max(v),
          "near_floor",min(v)<=max(empties)+resolution,flush=True)
for lang in LANGS:
    for n in G:
        av=samples[(lang,"aos",n)];fv=samples[(lang,"flat",n)]
        diffs=[a-f for a,f in zip(av,fv)]
        unresolved=(completed!=3 or min(av+fv)<=max(empties)+resolution
                    or not (min(diffs)>resolution or max(diffs)<-resolution))
        print("NATIVE_HWM_PAIRED",lang,n,"n",completed,"deltas_KiB",diffs,
              "median_KiB",statistics.median(diffs),"unresolved",unresolved,flush=True)
print("Whole process lifetime HWM; includes loader/runtime and possible launch floor; no floor subtraction, heap/PSS/COW/energy/DE claim.",flush=True)
if completed!=3: print("PROVISIONAL:",reason,flush=True)
if STOP_SIGNAL: raise SystemExit(128+STOP_SIGNAL)
