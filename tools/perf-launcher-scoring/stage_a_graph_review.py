#!/usr/bin/env python3
"""Read-only Stage A graph evidence. No configuration, compilation, installation
or execution of a graph command. Root must independently review the exact plan.
"""
import argparse
import collections
import hashlib
import importlib.util
import json
import os
from pathlib import Path
import re
import shlex
import stat
import subprocess
import sys

STAGE0_HEAD="bfc1afb27bf217c8c0aa9aa7b3622fa59431a030"
STAGE0_SHA256="50a961aff0410cfe97094d1425131b547a212026fada483816d9755cd917ff73"
BASE="d81952fb90e92a6d91a3ff974b1a21534673986a"
CAND="d84689bd52a4aa7d3ae26ee14419038686334c19"
ROOT_NAME="andromeda-score-d84689bd.nl4a8ruk"
REL="tools/perf-launcher-scoring/"
FILES=("stage_a_graph_review.py","stage_a_build.py")
ARCHIVE_NAMES=("desk_ui","desk_system","noctalia_auth_ui")
EXPECTED_COUNT=388
GENERATORS={
    "gen-tabler-glyphs.py":("ba42dc9972d2159453e80e81913a6b5aff1620d0",
                           ("libdesk-ui/data/tabler.json",),"tabler_glyphs.h"),
    "gen-symbols.py":("080026fd97aa64e1563ce253d6ea9799c88bcdaa",
                      ("libdesk-ui/data/symbols.toml","libdesk-ui/data/tabler.json"),"symbols.h"),
    "gen-design-tokens.py":("ceb4530c92a4bc544c10a8142e6e038a05323de2",
                            ("libdesk-ui/protocols/design-tokens.toml","libdesk-ui/protocols/theme-vocabulary.toml"),
                            "design_tokens.h"),
}
GIT_TEMPLATE="shell/src/core/git_revision.h.in"
GIT_TEMPLATE_BLOB="d7cf4672bfea6896511f3bb492eea8834e75d716"
SHELL_LAYER_BODY='"$1" client-header "$2" "$3" && sed -i s/namespace/name_space/g "$3"'
SYS_INPUT_DIRS=(Path("/usr/include"),Path("/usr/lib"),Path("/usr/lib64"),
                Path("/lib"),Path("/lib64"),Path("/usr/local/include"),Path("/usr/local/lib"),
                Path("/usr/share/wayland-protocols"))


def must(x, why):
    if not x: raise RuntimeError(why)


def hexdigest(data): return hashlib.sha256(data).hexdigest()


def digest(path):
    h=hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda:f.read(1<<20),b""): h.update(chunk)
    return h.hexdigest()


def canonical_json(data):
    return json.dumps(data,ensure_ascii=True,sort_keys=True,separators=(",",":")).encode("ascii")


def read_json(path):
    def unique(pairs):
        d={}
        for k,v in pairs:
            must(k not in d,"duplicate JSON key")
            d[k]=v
        return d
    return json.loads(path.read_text(),object_pairs_hook=unique)


def load_stage0():
    p=Path(__file__).resolve(strict=True).with_name("stage0.py")
    must(p.is_file() and not p.is_symlink() and digest(p)==STAGE0_SHA256,"wrong Stage0 helper bytes")
    spec=importlib.util.spec_from_file_location("scorer_stage0_exact",p)
    must(spec is not None and spec.loader is not None,"cannot load known Stage0 module")
    mod=importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod) # guarded main, definitions only
    must(mod.BASELINE==BASE and mod.CANDIDATE==CAND,"Stage0 pin mismatch")
    return mod


def helper_scope(m):
    os.environ["GIT_OPTIONAL_LOCKS"]="0"
    os.environ.update(CI="1",CARGO_BUILD_JOBS="2",CARGO_NET_OFFLINE="true")
    must(sys.flags.isolated and sys.dont_write_bytecode,"python3 -I -B required")
    must(os.getuid()!=0,"nonroot runner only")
    own=Path(__file__).resolve(strict=True)
    root=Path(m.one_line(m.git(Path.cwd().resolve(strict=True),"rev-parse","--show-toplevel"))).resolve(strict=True)
    must(own==root/(REL+FILES[0]),"graph helper has wrong checkout location")
    head=m.one_line(m.git(root,"rev-parse","HEAD"))
    must(m.one_line(m.git(root,"rev-list","--parents","-n","1",head)).split()==[head,STAGE0_HEAD],
         "helpers must be an exact single child of Stage0 harness")
    d=m.git(root,"diff-tree","--no-commit-id","--name-status","-r","-z",STAGE0_HEAD,head).split(b"\0")
    must(d[-1:]==[b""] and len(d)==2*len(FILES)+1,"unexpected child diff")
    found={(d[i],d[i+1].decode("utf-8")) for i in range(0,len(d)-1,2)}
    must(found=={(b"A",REL+name) for name in FILES},"unexpected harness child change")
    must(not m.git(root,"status","--porcelain","--untracked-files=no"),"helper checkout dirty")
    hashes={}
    for name in ("stage0.py",*FILES):
        p=root/(REL+name)
        must(p.resolve(strict=True)==p and p.is_file(),"helper path not ordinary tracked file")
        must(m.one_line(m.git(root,"hash-object","--no-filters",p))==
             m.one_line(m.git(root,"rev-parse","HEAD:"+REL+name)),"helper bytes mismatch")
        hashes[name]=digest(p)
    must(hashes["stage0.py"]==STAGE0_SHA256,"Stage0 bytes changed")
    return head,hashes


def private_paths(arg):
    home=Path(os.environ["HOME"]).resolve(strict=True)
    parent=home/"audit"; root=Path(arg)
    must(root==parent/ROOT_NAME and root.resolve(strict=True)==root,"wrong exact private Stage0 root")
    for p in (parent,root,root/"meta"):
        st=p.stat(follow_symlinks=False)
        must(stat.S_ISDIR(st.st_mode) and st.st_uid==os.getuid() and stat.S_IMODE(st.st_mode)==0o700,
             "private directory ownership/mode changed")
    src=root/"src"; b=src/"shell/build-score"; meta=root/"meta"
    must(src.resolve(strict=True)==src and b.resolve(strict=True)==b,"candidate directories not canonical")
    return root,src,b,meta


def safe_file(p, root):
    must(p.resolve(strict=True)==p and p.is_file() and not p.is_symlink() and p.is_relative_to(root),
         "unexpected evidence path: "+str(p))
    st=p.stat()
    must(st.st_uid==os.getuid(),"wrong evidence owner: "+str(p))
    return p


def run_metadata(m,b,kind,targets):
    ninja=m.local_tool("ninja")
    args=[m.local_tool("timeout"),"--signal=TERM","--kill-after=5s","40s",ninja,"-C",str(b),*kind,*targets]
    p=subprocess.run(args,stdout=subprocess.PIPE,stderr=subprocess.STDOUT,timeout=48,check=False)
    must(p.returncode==0,"Ninja graph metadata command failed")
    # No command from stdout executed. -n and -t commands are the only kinds passed.
    return p.stdout


def verify_blob(m,src,p,expected=None):
    rel=p.relative_to(src).as_posix()
    blob=m.one_line(m.git(src,"rev-parse","HEAD:"+rel))
    must(m.one_line(m.git(src,"hash-object","--no-filters",p))==blob,"tracked input bytes changed")
    if expected: must(blob==expected,"exact generator source blob mismatch "+rel)
    return blob


def graph_report(m,scratch):
    # Before any git/Ninja/timeout/Meson invocation require ordinary local tools.
    for name in ("git","ninja","meson","timeout"):
        p=Path(m.local_tool(name)).resolve(strict=True); st=p.stat()
        must(p.is_relative_to(Path("/usr/bin")) and stat.S_ISREG(st.st_mode) and st.st_uid==0 and not st.st_mode&0o022,
             "unexpected user or wrapper tool "+name)
    head,helpers=helper_scope(m)
    root,src,b,meta=private_paths(scratch)
    base_before=m.baseline_state()
    m.capacity(root.parent)
    m.source_state(src)
    current_alias=m.aliases(src)
    must(current_alias==m.aliases(m.BASE_SOURCE) and
         canonical_json(current_alias)==canonical_json(read_json(safe_file(meta/"aliases.json",meta))),
         "tracked alias receipt changed")
    receipt=read_json(safe_file(meta/"receipt.json",meta))
    must(receipt["status"]=="STAGE0_CONFIG_DRY_ONLY_OK" and receipt["candidate"]==CAND and
         receipt["harness"]==STAGE0_HEAD and receipt["baseline"]==BASE and receipt["scratch"]==str(root),
         "wrong exact Stage0 receipt")
    must(receipt["baseline_hashes"]==base_before,"baseline artifacts/metadata changed from Stage0")
    must(receipt["metadata"]["options"]=="test flag only" and receipt["metadata"]["compilers"]=="exact metadata parity"
         and receipt["metadata"]["dependency_entries_baseline"]==47
         and receipt["metadata"]["test_only_additions"]==1
         and receipt["metadata"]["production_compile_tokens"]==2
         and receipt["metadata"]["lazy_sonames"]=="exact","unexpected Stage0 metadata evidence")
    files=("intro-buildoptions.json","intro-compilers.json","intro-dependencies.json","intro-targets.json","intro-tests.json")
    for fname in files:
        must(digest(safe_file(meta/fname,meta))==digest(safe_file(b/"meson-info"/fname,b)),
             "live candidate metadata changed since Stage0 "+fname)
    ver={}
    for name in ("meson","ninja"):
        ver[name]=m.one_line(m.execute([m.local_tool(name),"--version"],limit=10))
    must(ver==read_json(safe_file(meta/"tool-versions.json",meta)),"tool versions changed")
    plan=read_json(safe_file(meta/"target-plan.json",meta))
    targets=plan["groups"]["A"]["targets"]
    archives=[plan["targets"][n] for n in ARCHIVE_NAMES]
    must(targets==["generated-headers",*archives] and len(set(archives))==3,"wrong Stage A archive targets")
    for p in plan["targets"].values():
        q=(b/p).resolve(strict=False)
        must(q.is_relative_to(b) and not q.exists(),"Stage0 target already built or escaped: "+p)
    cmd_data=safe_file(meta/"A-commands.txt",meta).read_bytes()
    dry_data=safe_file(meta/"A-dry.txt",meta).read_bytes()
    must(run_metadata(m,b,["-t","commands"],targets)==cmd_data,"Stage A command graph changed")
    must(run_metadata(m,b,["-n","-v"],targets)==dry_data,"Stage A dry graph changed")
    raw=cmd_data.decode("utf-8").splitlines()
    # Exact ninja tool output is one command per line. Strip only the actual
    # Ninja directory banner, if emitted by this version.
    lines=[line for line in raw if line.strip() and not line.startswith("ninja: Entering directory ")]
    must(len(lines)==EXPECTED_COUNT,"unexpected Stage A command count")
    compile_commands=read_json(safe_file(b/"compile_commands.json",b))
    def argv(command):
        return tuple(shlex.split(command,posix=True))
    compile_rows={}
    for row in compile_commands:
        a=tuple(row["arguments"]) if "arguments" in row else argv(row["command"])
        must(a not in compile_rows,"duplicate compile command")
        compile_rows[a]=row
    commands_hashes=[]; counts=collections.Counter(); ordinary_outputs=set()
    ordinary_sources=set(); generated_outputs=set(); generated_inputs=set()
    archive_members={}; external_paths=set(); custom=[]; errors=[]
    input_hashes={}; tool_hashes={}; source_hashes={}

    def to_path(value):
        p=Path(value)
        return (p if p.is_absolute() else b/p).resolve(strict=False)

    def owned_output(value, suffix=None):
        p=to_path(value)
        must(p.is_relative_to(b) and p!=b,"write path outside private build")
        if suffix: must(p.suffix==suffix,"unexpected output suffix")
        return p

    def read_path(value, *, tracked=False, packaged=False, predicted=False):
        p=to_path(value)
        if p.is_relative_to(b):
            must(predicted or p.is_file(),"generated input absent")
        elif p.is_relative_to(src):
            must(p.is_file() or p.is_dir(),"private source input absent")
            # Actual path may be through verified shell/subprojects alias.
            if tracked:
                must(p.is_file(),"tracked input not a file")
                verify_blob(m,src,p)
        elif packaged and p.is_relative_to(Path("/usr/share/wayland-protocols")):
            must(p.is_file() and p.suffix==".xml","unexpected protocol package input")
            external_paths.add(str(p))
        else:
            must(any(p.is_relative_to(base.resolve(strict=False)) for base in SYS_INPUT_DIRS),
                 "unknown external path")
            external_paths.add(str(p))
        return p

    def hash_input(p):
        must(p.is_file(),"generator input is not a regular file")
        h=digest(p); input_hashes[str(p)]=h

    def tool(token, permitted):
        p=Path(token)
        if not p.is_absolute():
            must("/" not in token,"relative executable path")
            p=Path(m.local_tool(token))
        q=p.resolve(strict=True)
        must(q.is_relative_to(Path("/usr/bin")) or q.is_relative_to(Path("/usr/lib")),"nonlocal program")
        st=q.stat()
        must(stat.S_ISREG(st.st_mode) and os.access(q,os.X_OK) and st.st_uid==0 and not st.st_mode&0o022,
             "not ordinary system tool")
        must(permitted(p.name) and permitted(q.name),"unknown executable identity")
        if str(q) not in tool_hashes: tool_hashes[str(q)]=digest(q)
        return q

    def mkgen(kind,a,source,out):
        p=owned_output(out)
        must(str(p) not in generated_outputs,"duplicate generated output")
        generated_outputs.add(str(p))
        custom.append({"kind":kind,"argv":list(a),"input":str(source),"output":str(p)})

    def scan(a):
        must(len(a)==4 and a[1] in ("client-header","private-code","public-code"),"unexpected scanner arguments")
        tool(a[0],lambda v:v=="wayland-scanner")
        p=read_path(a[2],tracked=False,packaged=True)
        must(p.is_file() and p.suffix==".xml" and (p.is_relative_to(src) or p.is_relative_to(Path("/usr/share/wayland-protocols"))),
             "unapproved XML location")
        if p.is_relative_to(src): verify_blob(m,src,p)
        hash_input(p); owned_output(a[3],".h" if a[1]=="client-header" else ".c")
        mkgen("wayland-scanner",a,p,a[3])

    def compile_one(a,row):
        tool(a[0],lambda v:bool(re.fullmatch(r"(?:cc|c\+\+|gcc|g\+\+)(?:-[0-9.]+)?|(?:x86_64-[\w-]+-)?(?:gcc|g\+\+)(?:-[0-9.]+)?",v)))
        must(Path(row["directory"]).resolve(strict=True)==b,"unexpected compilation cwd")
        must(a.count("-c")==1 and a.count("-o")==1,"compile command not a single translation unit")
        output=owned_output(a[a.index("-o")+1],".o")
        candidate=read_path(a[a.index("-c")+1],predicted=True)
        declared=Path(row["file"])
        must(to_path(str(declared))==candidate and (candidate.is_relative_to(src) or candidate.is_relative_to(b)),
             "compile input differs from exact own source graph")
        if candidate.is_relative_to(src):
            must(candidate.is_file() and any(candidate.is_relative_to(src/d) for d in m.SOURCE_DIRS),
                 "compile input outside scoped tracked source")
            ordinary_sources.add(str(candidate))
        elif not candidate.exists(): generated_inputs.add(str(candidate))
        must(str(output) not in ordinary_outputs,"duplicate compiler output")
        ordinary_outputs.add(str(output))
        bad=("-fplugin","-specs","--specs","-wrapper","-save-temps","-fmodule-mapper","--sysroot","-fprofile","-B","-Xlinker")
        for i,v in enumerate(a):
            must(not v.startswith(bad) and not v.startswith("@"),"unknown compiler control flag or response file")
            if v in ("-MF","-MQ","-MT"):
                must(i+1<len(a),"missing compiler dependency output")
                owned_output(a[i+1])
            if v.startswith("-MF") and v!="-MF": owned_output(v[3:])
            if v in ("-I","-isystem","-iquote","-idirafter","-include","-imacros"):
                must(i+1<len(a),"missing include input")
                read_path(a[i+1],predicted=True)
            elif v.startswith("-I") and v!="-I": read_path(v[2:],predicted=True)
            elif v.startswith("-isystem") and v!="-isystem": read_path(v[len("-isystem"):],predicted=True)
            elif v.startswith("/") and i>0: read_path(v,predicted=True)
            elif v.startswith("-D") and '="/' in v:
                p=to_path(v.split('="',1)[1].rstrip('"'))
                must(p.is_relative_to(root),"absolute preprocessor path outside approved scratch")
        return "compile"

    for no,line in enumerate(lines,1):
        commands_hashes.append(hexdigest(line.encode("utf-8")))
        try:
            a=argv(line)
            must(a,"empty command")
            name=Path(a[0]).name
            # Exact compile DB token match, not arbitrary executable allowlist.
            if a in compile_rows:
                lexer=shlex.shlex(line,posix=True,punctuation_chars=";&|<>"); lexer.whitespace_split=True; lexer.commenters=""
                must(not any(re.fullmatch(r"[;&|<>]+",t) for t in lexer) and "$(" not in line and "`" not in line and "${" not in line,
                     "compiler command contains unexpected shell control")
                kind=compile_one(a,compile_rows[a])
            elif name=="wayland-scanner":
                scan(a);kind="wayland-scanner"
            elif name in ("sh","bash") or name=="dash":
                must(len(a)==7 and a[1]=="-c" and a[2]==SHELL_LAYER_BODY and a[3]=="_","unknown shell or compound body")
                tool(a[0],lambda v:v in ("sh","bash","dash"))
                tool("sed",lambda v:v=="sed")
                scan((a[4],"client-header",a[5],a[6]))
                must(to_path(a[5])==src/"libdesk-ui/protocols/wlr-layer-shell-unstable-v1.xml" and
                     to_path(a[6]).name=="wlr-layer-shell-unstable-v1-client-protocol.h","wrong layer-shell generator paths")
                # scan already recorded output; replace with exact full shell form for review.
                custom[-1]["kind"]="exact-layer-shell-sed";custom[-1]["argv"]=list(a)
                kind="exact-layer-shell-sed"
            elif re.fullmatch(r"python3(?:\.[0-9]+)?",name):
                tool(a[0],lambda v:bool(re.fullmatch(r"python3(?:\.[0-9]+)?",v)))
                must(len(a)>=3,"missing Python script")
                script=to_path(a[1]);spec=GENERATORS.get(script.name)
                must(spec is not None and script==src/"libdesk-ui/protocols"/script.name,"unknown Python generator")
                blob,inputs,out=spec
                must(len(a)==len(inputs)+3 and tuple(to_path(x) for x in a[2:-1])==tuple(src/i for i in inputs),
                     "Python generator input or argument shape differs")
                verify_blob(m,src,script,blob);source_hashes[str(script)]=blob;hash_input(script)
                for p in inputs:
                    q=src/p;verify_blob(m,src,q);hash_input(q)
                p=owned_output(a[-1],".h")
                must(p.parent==b/"subprojects/libdesk-ui" and p.name==out,"Python generator output differs")
                mkgen("python-header",a,script,a[-1]);kind="python-header"
            elif name=="meson":
                tool(a[0],lambda v:v=="meson")
                must(len(a)==15 and a[1:3]==("--internal","vcstagger"),"unknown Meson action")
                # Exact Meson vcstagger form: input/output/fallback/source dir/
                # replacement/regex and git describe only. Unknown actual shape HOLD.
                must(a[5]=="unknown" and to_path(a[6])==src/"shell" and a[7]=="@VCS_TAG@" and a[8]=="(.*)",
                     "unexpected vcs tag configuration")
                must(a[10:]==("describe","--tags","--always","--dirty=-dirty","--abbrev=12"),
                     "unexpected git command")
                tool(a[9],lambda v:v=="git")
                inp=to_path(a[3]); out=owned_output(a[4],".h")
                must(inp==src/GIT_TEMPLATE and out==b/"noctalia_git_revision.h","wrong vcs tag paths")
                verify_blob(m,src,inp,GIT_TEMPLATE_BLOB);hash_input(inp)
                mkgen("meson-vcstagger",a,inp,a[4]);kind="meson-vcstagger"
            elif name=="rm":
                must(len(a)>=7 and a[1]=="-f" and a[3]=="&&","unknown archive compound")
                tool(a[0],lambda v:v=="rm")
                ar=Path(a[4]).name
                tool(a[4],lambda v:bool(re.fullmatch(r"(?:[\w-]+-)?(?:gcc-)?ar(?:-[0-9.]+)?",v)))
                must(re.fullmatch(r"[csrDT]+",a[5]) is not None and all(c in a[5] for c in "csr"),
                     "unexpected archive operation")
                archive=owned_output(a[2],".a")
                must(owned_output(a[6],".a")==archive and archive.relative_to(b).as_posix() in archives,
                     "archive remove/write not exactly intended own archive")
                must(not archive.exists(),"unexpected existing Stage A archive output")
                members=[str(owned_output(x,".o")) for x in a[7:]]
                must(members and len(set(members))==len(members),"empty or duplicate archive member")
                archive_members[str(archive)]=members
                custom.append({"kind":"exact-archive-compound","output":str(archive),"members":len(members),
                               "tool":ar,"argv_sha256":hexdigest(line.encode()),"member_list_sha256":hexdigest(canonical_json(members))})
                kind="exact-archive-compound"
            else:
                raise RuntimeError("unknown graph command")
            counts[kind]+=1
        except Exception as e:
            # Unknown/unsupported path or command is not approved. Root sees
            # actual shape, digest and full short command; large line remains
            # exactly in original Stage0 private graph.
            errors.append({"line":no,"reason":str(e)[:350],"command":line[:1800],"line_sha256":commands_hashes[-1]})
    if set(archive_members)!={str(b/p) for p in archives}:
        errors.append({"reason":"missing or extra intended archive compound"})
    if not all(set(v)<=ordinary_outputs for v in archive_members.values()):
        errors.append({"reason":"archive member object outside approved compilation set"})
    if not generated_inputs<=generated_outputs:
        errors.append({"reason":"unknown generated inputs","paths":sorted(generated_inputs-generated_outputs)[:20]})
    if m.baseline_state()!=base_before:
        errors.append({"reason":"baseline changed during read-only review"})
    m.source_state(src)
    controls={}
    for p in (b/"build.ninja",b/"compile_commands.json",b/"lazy-sonames.txt",meta/"receipt.json",meta/"target-plan.json",
              meta/"aliases.json",meta/"tool-versions.json",meta/"selected-compile-rows.json",
              *(meta/f for f in files)):
        controls[str(p)]=digest(p)
    report={"status":"HOLD_STAGE_A_GRAPH" if errors else "REVIEW_READY_NOT_APPROVED",
            "candidate":CAND,"stage0":STAGE0_HEAD,"helper_head":head,"helper_hashes":helpers,
            "scratch":str(root),"targets":targets,"command_count":len(lines),"counts":dict(counts),
            "commands_sha256":hexdigest(cmd_data),"dry_sha256":hexdigest(dry_data),
            "command_line_hashes_sha256":hexdigest(canonical_json(commands_hashes)),
            "control_hashes":controls,"baseline_hashes":base_before,"tools":tool_hashes,
            "generator_inputs":input_hashes,"generator_blobs":source_hashes,"external_paths":sorted(external_paths),
            "ordinary_sources":len(ordinary_sources),"ordinary_outputs":len(ordinary_outputs),
            "ordinary_source_paths_sha256":hexdigest(canonical_json(sorted(ordinary_sources))),
            "ordinary_output_paths_sha256":hexdigest(canonical_json(sorted(ordinary_outputs))),
            "custom":custom,"errors":errors[:20],"error_count":len(errors),"error_digest":hexdigest(canonical_json(errors))}
    return report


def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument("--scratch-root",required=True)
    a=p.parse_args()
    m=load_stage0()
    report=graph_report(m,a.scratch_root)
    print("STAGE_A_REVIEW_SHA256",hexdigest(canonical_json(report)),flush=True)
    print(json.dumps(report,sort_keys=True,ensure_ascii=True),flush=True)
    return 1 if report["error_count"] else 0


if __name__=="__main__":
    try: raise SystemExit(main())
    except Exception as exc:
        print("HOLD_STAGE_A_GRAPH",type(exc).__name__,str(exc)[:900],flush=True)
        raise SystemExit(1)
