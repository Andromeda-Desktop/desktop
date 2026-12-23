#!/usr/bin/env python3
"""Run218 exact saved ELF metadata + four named runtime library static reads, no target/loader."""
import argparse,hashlib,json,os,re,stat,subprocess
from pathlib import Path
PREVIOUS_HELPER="f08f47b729db988c9a774bb931da1b59a688ac7a"
SCRIPT="tools/perf-scroll-native/geometry_static.py"
ROOT=Path.home()/"audit/scroll-e4f231c8-qeovy6rp/geometry-seven-object"
TARGET="scrolling-layout-geometry-only-test"
SHA="47692a9d91ddee98c56d80b5f6271358a50430cee9bc62f098eda63a4367a5e8"
FILES={
 "geometry-elf-header.txt":(981,"9d5bdf005b8e0d6a9f55ca00190880bedf8dfa4c7a8cec01e4b04e14e493102a"),
 "geometry-elf-program.txt":(2338,"f59bebcbb19c9c4d879afd6e2fe516360210ba248489709c8034140a9b32b099"),
 "geometry-elf-dynamic.txt":(1616,"a87b3c30c943a94e0c9e65f75a44279815376eca6f4d2e2a9de4d3a45753cc18"),
 "geometry-elf-sections.txt":(3369,"2434c077122c82bea92c030831247087363ea11abe9b083f97299f1b4a4dfb22"),
 "geometry-elf-relocations.txt":(25372,"3a1f3c6c4f0e656ab737b9f9edcbe54c9fb14a149860838f0202cc1a752f4586"),
 "geometry-elf-symbols.txt":(103350,"2ba56d1d6374bfd9e451f93651a79d56ea3aea81b356a95ef61c81964941b11f"),
 "geometry-init_array.txt":(103,"6970a543624026174f323bb6f3b27f80bda941b3089cf5221b75ee1b15f86238"),
 "geometry-fini_array.txt":(95,"28b8d72a1f85d0f341481e4dc8146feac1d43268d2bab4df745f83ebcf53ae22")}
SLOTS={0x92750:0x13460,0x92758:0x13360,0x92760:0x13410}
ADDRESSES={0x3000:"DT_INIT",0x79648:"DT_FINI",0x13460:"init[0]",0x13360:"init[1]",0x13410:"fini[0]"}
LIBS=("libstdc++.so.6","libm.so.6","libgcc_s.so.1","libc.so.6")
READELF_SHA="a72f12f3dd8c560554a3ba818bcecbda9178db5befbcc64d91bbb6a241fc21bc"
def need(ok,msg):
    if not ok:raise RuntimeError(msg)
def emit(event,**fields): print(json.dumps({"event":event,**fields},sort_keys=True),flush=True)
def data(p,size,sha,private=False):
    st=p.lstat()
    need(p.resolve(strict=True)==p and stat.S_ISREG(st.st_mode) and st.st_uid==os.geteuid()
         and st.st_nlink==1 and st.st_size==size,"unexpected file metadata "+str(p))
    if private:need(stat.S_IMODE(st.st_mode)==0o600,"private receipt mode differs")
    raw=p.read_bytes()
    need(hashlib.sha256(raw).hexdigest()==sha,"hash differs "+str(p))
    return raw
def symrows(text):
    result=[]
    for l in text.splitlines():
        m=re.match(r"\s*\d+:\s+([a-fA-F0-9]+)\s+(\d+)\s+(\S+)\s+(\S+)\s+(\S+)\s+(\S+)\s+(.*)",l)
        if m:result.append((int(m[1],16),int(m[2]),m[3],m[6],m[7].strip(),l.strip()))
    return result
def dyn(text):
    return [m.group(1) for m in re.finditer(r"\(NEEDED\)\s+Shared library: \[([^]]+)\]",text)]
def fingerprint(p):
    st=p.lstat()
    need(stat.S_ISREG(st.st_mode) and st.st_uid==0 and not st.st_mode&0o022,"installed runtime/tool not canonical root owned: "+str(p))
    h=hashlib.sha256()
    with p.open("rb") as f:
        for chunk in iter(lambda:f.read(1<<20),b""):h.update(chunk)
    end=p.lstat()
    need((st.st_dev,st.st_ino,st.st_size,st.st_mtime_ns)==
         (end.st_dev,end.st_ino,end.st_size,end.st_mtime_ns),"installed file changed")
    return h.hexdigest(),st.st_size
need(os.environ.get("PATH")=="/usr/bin:/bin" and not any(k.startswith("LD_") or k in
    ("DISPLAY","WAYLAND_DISPLAY","WAYLAND_SOCKET") for k in os.environ),"clean invocation required")
ap=argparse.ArgumentParser()
ap.add_argument("--helper-head",required=True)
args=ap.parse_args()
need(re.fullmatch("[0-9a-f]{40}",args.helper_head),"exact helper SHA required")
repo=Path(__file__).resolve(strict=True).parents[2]
need(Path.cwd().resolve(strict=True)==repo and Path(__file__).resolve(strict=True)==repo/SCRIPT,
     "exact helper checkout/path required")
def git(*argv):
    env={k:v for k,v in os.environ.items() if k in ("PATH","HOME","LANG","LC_ALL","GIT_NO_LAZY_FETCH","GIT_LFS_SKIP_SMUDGE","GIT_TERMINAL_PROMPT")}
    r=subprocess.run(["git","-c","core.hooksPath=/dev/null","-C",str(repo),*argv],
                     stdin=subprocess.DEVNULL,stdout=subprocess.PIPE,stderr=subprocess.PIPE,
                     env=env,timeout=20,check=False)
    need(r.returncode==0 and len(r.stdout)<1000000,"Git metadata guard failed")
    return r.stdout.decode("utf-8").strip()
need(git("rev-parse","HEAD")==args.helper_head,"helper HEAD differs")
need(git("rev-list","--parents","-n","1","HEAD").split()==[args.helper_head,PREVIOUS_HELPER],
     "must be one direct child of run218 link helper")
need(git("diff","--name-status",PREVIOUS_HELPER,args.helper_head)=="A\t"+SCRIPT,
     "only exact static metadata script addition allowed")
need(git("hash-object","--no-filters",SCRIPT)==git("rev-parse","HEAD:"+SCRIPT),"static helper tracked blob differs")
git("diff","--quiet","--no-ext-diff")
git("diff","--quiet","--cached","--no-ext-diff")
st=ROOT.lstat();need(ROOT.resolve(strict=True)==ROOT and stat.S_ISDIR(st.st_mode) and
                     st.st_uid==os.geteuid() and stat.S_IMODE(st.st_mode)==0o700,"owned scratch differs")
target=ROOT/TARGET;data(target,672328,SHA)
saved={name:data(ROOT/name,size,sha,True).decode("utf-8") for name,(size,sha) in FILES.items()}
header=saved["geometry-elf-header.txt"]
need("ELF64" in header and "little endian" in header and "X86-64" in header and
     re.search(r"Type:\s+DYN\b",header),"target ELF class/machine differs")
need(tuple(dyn(saved["geometry-elf-dynamic.txt"]))==LIBS,"direct dependency list differs")
syms=symrows(saved["geometry-elf-symbols.txt"])
dynsyms=symrows(saved["geometry-elf-symbols.txt"].split("Symbol table '.symtab'")[0])
matches={}
for v,role in ADDRESSES.items():
    matches[role]=[l for val,n,typ,ndx,name,l in syms if ndx!="UND" and
                   (val==v or (n and val<=v<val+n))]
rels=saved["geometry-elf-relocations.txt"].splitlines()
slots={}
for v,want in SLOTS.items():
    rows=[l.strip() for l in rels if re.match(r"^\s*0*"+format(v,"x")+r"\s",l)]
    need(len(rows)==1 and "R_X86_64_RELATIVE" in rows[0] and int(rows[0].split()[-1],16)==want,
         "constructor relocation not exact expected RELATIVE addend "+str(rows))
    slots[hex(v)]=rows[0]
undefined=sorted({name for val,n,typ,ndx,name,l in dynsyms if ndx=="UND" and name})
ifuncs=sorted({name for v,n,typ,ndx,name,l in syms if typ=="IFUNC"})
emit("TARGET_INIT_RECEIPT",target_sha256=SHA,slots=slots,symbol_matches=matches,
     target_ifunc=ifuncs,target_irelative=[l.strip() for l in rels if "IRELATIVE" in l],
     undefined_dynamic_symbols=undefined,
     main_start_symbols=[l for v,n,typ,ndx,name,l in syms if name in ("main","_start")],
     interpreter=[l.strip() for l in saved["geometry-elf-program.txt"].splitlines() if "Requesting program interpreter" in l],
     runtime_executed=False)
readelf=Path("/usr/bin/readelf").resolve(strict=True)
need(readelf==Path("/usr/bin/readelf") and fingerprint(readelf)[0]==READELF_SHA,"readelf differs")
env={k:v for k,v in os.environ.items() if k in ("PATH","HOME","LANG","LC_ALL")}
def meta(*args):
    r=subprocess.run([str(readelf),*map(str,args)],stdin=subprocess.DEVNULL,
                     stdout=subprocess.PIPE,stderr=subprocess.PIPE,env=env,timeout=20,check=False)
    need(r.returncode==0 and len(r.stdout)<4*1024**2 and len(r.stderr)<100000,"readelf metadata failed/cap")
    return r.stdout.decode("utf-8")
for name in LIBS:
    p=(Path("/usr/lib")/name).resolve(strict=True)
    need(p.is_relative_to("/usr/lib") or p.is_relative_to("/usr/lib64"),"named runtime outside allowed library path")
    sha,size=fingerprint(p)
    d=meta("-dW",p);s=symrows(meta("--dyn-syms","-W",p));r=meta("-rW",p)
    soname=re.findall(r"\(SONAME\)\s+Library soname: \[([^]]+)\]",d)
    need(soname==[name],"named runtime SONAME mismatch")
    ifunc=sorted({sym for v,n,typ,ndx,sym,l in s if typ=="IFUNC" and ndx!="UND"})
    emit("NAMED_RUNTIME_STATIC",soname=name,canonical=str(p),sha256=sha,bytes=size,needed=dyn(d),
         loader_tags=[l.strip() for l in d.splitlines() if re.search(r"\((?:PREINIT_ARRAY|PREINIT_ARRAYSZ|INIT|INIT_ARRAY|INIT_ARRAYSZ|FINI|FINI_ARRAY|FINI_ARRAYSZ|RPATH|RUNPATH|AUDIT|DEPAUDIT|FILTER|AUXILIARY)\)",l)],
         dynamic_ifunc_count=len(ifunc),dynamic_ifunc_first=ifunc[:16],
         irelative_count=sum("IRELATIVE" in l for l in r.splitlines()),runtime_executed=False)
    need(fingerprint(p)==(sha,size),"named runtime changed during metadata")
data(target,672328,SHA)
emit("STATIC_ONLY_END",runtime_executed=False,interpretation="symbol/relocation evidence only; no loader or isolation proof")
