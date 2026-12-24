#!/usr/bin/env python3
"""Read-only exact Stage B graph review; no build, command execution, or approval."""
import argparse,collections,hashlib,importlib.util,json,os,re,shlex,stat,sys
from pathlib import Path

META_HEAD="d33b49777a92b7f6e87c40596bd3d43c807c8473"
V1_HEAD="948398f211e2013aa24716fc9c5f7f86592eea65"
V1_TREE="d71f9efa0e4584479cd4348b6b67f6eec3da6843"
V1_GRAPH_BLOB="6cb10114b89d8893b0f62b1261c05ef23885dcd7"
V1_BUILD_BLOB="9ff1f8d3bf818eefc38205f0ad1043c3ca8aa007"
V1_BUILD_SHA="e0a10ceaaff72b251fd34b61fd53e02579fb2ca90486f6c825dea90527fb8129"
META_TREE="356b8ced4b1234a97c68c980a5e4493a81238090"
META_BLOB="44e7138080f8134a80940e6e065bdf6b5acbe523"
META_SHA="279f02ee97fe4c608f27bd5159c68da53e0e0bf699d33343302d3925e84cc6f6"
META_REPORT_SHA="f7fe867d0d35e04f9613da34c59abbfb2f4a44d31b2bd0c1501213adcb2518c8"
REL="tools/perf-launcher-scoring/"
FILES=("stage_b_graph_review.py","stage_b_build.py")
B_TARGET="libnoctalia_core.a"
B_RAW_RSP_SHA="51e6b87ba82381e3fb869fbc1aefb59caa011fa862046a1f0ca2490e32e3de59"
B_RSP_EXP_SHA="54443d21400df345a6517685565d54120b25935ee179bd56988e2a84fc99164b"
B_RSP_MEM_SHA="6f5f596a5e12be47df6c085b69bd3147de9520195903a614591d6f467e775369"
B_DRY_SHA="ff7509b4504bff8c4c940fe123d60a59d56f6d7c23b079d3ea7dcef5d3fff4ee"
B_FULL_SHA="767db4faed72d7bb0844083c17dd2283de184822f7bcdff3d7c6f9c837278ae6"
B_GROUPS={"libnoctalia_core.a.p":473,"libluau.a.p":59,"libmaterial_color_utilities.a.p":27}
SCANNERS=[
  {
    "argv": [
      "/usr/bin/wayland-scanner",
      "private-code",
      "/usr/share/wayland-protocols/staging/ext-workspace/ext-workspace-v1.xml",
      "ext-workspace-v1-client-protocol.c"
    ],
    "sha": "a540393fc7c6dfe880bb0e68c1dcac97a432d158d2a1d173dcbd6515af009f54"
  },
  {
    "argv": [
      "/usr/bin/wayland-scanner",
      "private-code",
      "/usr/share/wayland-protocols/staging/ext-foreign-toplevel-list/ext-foreign-toplevel-list-v1.xml",
      "ext-foreign-toplevel-list-v1-client-protocol.c"
    ],
    "sha": "fb67b0bdb5bdf5e21a7e0e1ce52062ac43030727063f8a6f9c8cd39b9976a339"
  },
  {
    "argv": [
      "/usr/bin/wayland-scanner",
      "private-code",
      "/usr/share/wayland-protocols/staging/ext-data-control/ext-data-control-v1.xml",
      "ext-data-control-v1-client-protocol.c"
    ],
    "sha": "13d717eae70f4eee88ae65de110e5473d74d35eed8345a582f40465d03d4be79"
  },
  {
    "argv": [
      "/usr/bin/wayland-scanner",
      "private-code",
      "/usr/share/wayland-protocols/staging/ext-session-lock/ext-session-lock-v1.xml",
      "ext-session-lock-v1-client-protocol.c"
    ],
    "sha": "d7637bd91ea8a674420b350947055bcd4fbfa4e6c9289d48ba6aef036a80c24f"
  },
  {
    "argv": [
      "/usr/bin/wayland-scanner",
      "private-code",
      "/usr/share/wayland-protocols/staging/ext-image-capture-source/ext-image-capture-source-v1.xml",
      "ext-image-capture-source-v1-client-protocol.c"
    ],
    "sha": "ae4d97039c7b085fec55a84ee47f2335540a2b06c850c29804a5794b36969d7f"
  },
  {
    "argv": [
      "/usr/bin/wayland-scanner",
      "private-code",
      "/usr/share/wayland-protocols/staging/ext-image-copy-capture/ext-image-copy-capture-v1.xml",
      "ext-image-copy-capture-v1-client-protocol.c"
    ],
    "sha": "29c2bd05261abd1cd956c28c9d709be647cddb05e34021a055f38188be4679c7"
  },
  {
    "argv": [
      "/usr/bin/wayland-scanner",
      "private-code",
      "../protocols/virtual-keyboard-unstable-v1.xml",
      "virtual-keyboard-unstable-v1-client-protocol.c"
    ],
    "sha": "999a1e17155432ea303fe1a7b0e0a2a89a6fe8a808d89336a196729b8fd771ef"
  },
  {
    "argv": [
      "/usr/bin/wayland-scanner",
      "private-code",
      "../protocols/wlr-foreign-toplevel-management-unstable-v1.xml",
      "wlr-foreign-toplevel-management-unstable-v1-client-protocol.c"
    ],
    "sha": "bd720d620c7e9605d283443d9aea574fa1c5d52d330b905655f8716696ea44a6"
  },
  {
    "argv": [
      "/usr/bin/wayland-scanner",
      "private-code",
      "../protocols/wlr-data-control-unstable-v1.xml",
      "wlr-data-control-unstable-v1-client-protocol.c"
    ],
    "sha": "1005b8846814370f024d4daa46d3db5ce1aca4ed4d4a7890e7257d782784753a"
  },
  {
    "argv": [
      "/usr/bin/wayland-scanner",
      "private-code",
      "../protocols/wlr-gamma-control-unstable-v1.xml",
      "wlr-gamma-control-unstable-v1-client-protocol.c"
    ],
    "sha": "f08e682ed459e1234d9f38818371675a755c2d16efe3b09db16245ac36686515"
  },
  {
    "argv": [
      "/usr/bin/wayland-scanner",
      "private-code",
      "../protocols/wlr-output-power-management-unstable-v1.xml",
      "wlr-output-power-management-unstable-v1-client-protocol.c"
    ],
    "sha": "7be659c1615f262cbba64579fcc886b898af181a65f36bd923a3c6c5981e43ba"
  },
  {
    "argv": [
      "/usr/bin/wayland-scanner",
      "private-code",
      "../protocols/wlr-screencopy-unstable-v1.xml",
      "wlr-screencopy-unstable-v1-client-protocol.c"
    ],
    "sha": "f3c8d3bc6ea235950a3e25d1ade7c0937517a4e679953aa8cd64bffdb198eed1"
  },
  {
    "argv": [
      "/usr/bin/wayland-scanner",
      "private-code",
      "../protocols/desktop-unstable-v1.xml",
      "desktop-unstable-v1-client-protocol.c"
    ],
    "sha": "8ebce72a507e6770aee9753e38a01284f62a2a0f205d297156b73601fc0b53ae"
  },
  {
    "argv": [
      "/usr/bin/wayland-scanner",
      "private-code",
      "../protocols/andromeda-toplevel-thumbnail-v1.xml",
      "andromeda-toplevel-thumbnail-v1-client-protocol.c"
    ],
    "sha": "6d0a4ce0e7c861f6c93585d5075b84a18b9c6f99871d0518443f6a608e78655a"
  }
]

def must(v,why):
    if not v:raise RuntimeError(why)
def digest(p):
    h=hashlib.sha256()
    with p.open("rb") as f:
        for block in iter(lambda:f.read(1<<20),b""):h.update(block)
    return h.hexdigest()
def sha(x):return hashlib.sha256(x).hexdigest()
def canonical(x):return json.dumps(x,ensure_ascii=True,sort_keys=True,separators=(",",":")).encode("ascii")
def argv(line):return tuple(shlex.split(line,posix=True))
def load_meta():
    p=Path(__file__).resolve(strict=True).with_name("stage_b_metadata.py")
    must(p.is_file() and not p.is_symlink() and digest(p)==META_SHA,"wrong exact Stage B metadata helper")
    spec=importlib.util.spec_from_file_location("stage_b_metadata_exact",p)
    must(spec is not None and spec.loader is not None,"metadata import unavailable")
    mod=importlib.util.module_from_spec(spec);spec.loader.exec_module(mod)
    return mod

def scope(md,m):
    root=Path(m.one_line(m.git(Path.cwd().resolve(strict=True),"rev-parse","--show-toplevel"))).resolve(strict=True)
    must(Path(__file__).resolve(strict=True)==root/(REL+FILES[0]),"helper location mismatch")
    head=m.one_line(m.git(root,"rev-parse","HEAD"))
    must(m.one_line(m.git(root,"rev-list","--parents","-n","1",META_HEAD)).split()==[META_HEAD,md.PARENT] and
         m.one_line(m.git(root,"rev-parse",META_HEAD+"^{tree}"))==META_TREE,"metadata helper ancestry changed")
    must(m.git(root,"diff-tree","--no-commit-id","--name-status","-r","-z",md.PARENT,META_HEAD)==
         b"A\0"+(REL+md.NAME).encode()+b"\0","metadata helper original diff changed")
    must(m.one_line(m.git(root,"rev-list","--parents","-n","1",V1_HEAD)).split()==[V1_HEAD,META_HEAD] and
         m.one_line(m.git(root,"rev-parse",V1_HEAD+"^{tree}"))==V1_TREE,"original graph helper ancestry changed")
    d=m.git(root,"diff-tree","--no-commit-id","--name-status","-r","-z",META_HEAD,V1_HEAD).split(b"\0")
    must(d[-1:]==[b""] and len(d)==5 and {(d[i],d[i+1].decode()) for i in (0,2)}==
         {(b"A",REL+name) for name in FILES},"original helper child not exact two additions")
    must(m.one_line(m.git(root,"rev-parse",V1_HEAD+":"+REL+FILES[0]))==V1_GRAPH_BLOB and
         m.one_line(m.git(root,"rev-parse",V1_HEAD+":"+REL+FILES[1]))==V1_BUILD_BLOB,
         "original graph/build helper blobs changed")
    must(m.one_line(m.git(root,"rev-list","--parents","-n","1",head)).split()==[head,V1_HEAD],
         "not direct original graph helper child")
    must(m.git(root,"diff-tree","--no-commit-id","--name-status","-r","-z",V1_HEAD,head)==
         b"M\0"+(REL+FILES[0]).encode()+b"\0","correction not exact one-file modification")
    must(not m.git(root,"status","--porcelain","--untracked-files=no"),"helper checkout dirty")
    hashes={}
    for name in (md.NAME,*FILES,"stage_a_graph_review.py","stage_a_build.py","stage0.py"):
        p=root/(REL+name)
        must(p.resolve(strict=True)==p and p.is_file(),"helper alias")
        must(m.one_line(m.git(root,"hash-object","--no-filters",p))==m.one_line(m.git(root,"rev-parse","HEAD:"+REL+name)),
             "working helper bytes altered")
        hashes[name]=digest(p)
    must(hashes[md.NAME]==META_SHA and m.one_line(m.git(root,"rev-parse","HEAD:"+REL+md.NAME))==META_BLOB and
         hashes[FILES[1]]==V1_BUILD_SHA and m.one_line(m.git(root,"rev-parse","HEAD:"+REL+FILES[1]))==V1_BUILD_BLOB and
         hashes["stage_a_graph_review.py"]==md.GRAPH_SHA and hashes["stage_a_build.py"]==md.BUILD_SHA,
         "prior helper bytes changed")
    return head,hashes

def metadata_snapshot(md,g,m,root,src,b,meta,env):
    baseline=m.baseline_state()
    must(baseline==md.read_json(meta/"receipt.json")["baseline_hashes"],"baseline changed")
    m.source_state(src)
    for tree in (src,m.BASE_SOURCE):
        must(not m.git(tree,"status","--porcelain","--untracked-files=no","--","protocol","motion"),"shared source dirty")
    must(canonical(m.aliases(src))==canonical(md.read_json(meta/"aliases.json")),"source aliases changed")
    for rel,h in md.CONTROL.items():
        p=root/rel;must(p.resolve(strict=True)==p and p.is_relative_to(root) and digest(p)==h,"run211 control changed")
    for rel,h in md.INPUTS.items():
        p=Path(rel) if rel.startswith("/") else root/rel
        must(p.resolve(strict=True)==p and digest(p)==h,"run211 generator input changed")
    for name,h in md.TOOLS.items():
        p=Path(name);st=p.stat()
        must(p.resolve(strict=True)==p and p.is_relative_to(Path("/usr/bin")) and stat.S_ISREG(st.st_mode) and st.st_uid==0 and
             not st.st_mode&0o022 and digest(p)==h,"run211 tool changed")
    must(g.check_jemalloc()["sha256"]=="a3ba8139eebaa5bec5ff2185d2688a8552e8014a397ef130af523be09b239909","named dependency changed")
    info,members,generated,a_lines,vcs,cm=md.read_stage_a(g,m,root,src,b,meta,env)
    bmeta=md.describe_graph(g,m,root,src,b,meta,a_lines,vcs,cm)
    record={"status":"STAGE_B_METADATA_ONLY_NOT_APPROVED","helper_head":META_HEAD,"stage_a_head":md.PARENT,
            "candidate":g.CAND,"scratch":str(root),"stage_a_review_sha256":md.A_REVIEW,
            "stage_a":info,"stage_b":bmeta,"execution_env_sha256":sha(canonical(env)),
            "controls_unchanged":True,"baseline_unchanged":True}
    must(sha(canonical(record))==META_REPORT_SHA,"exact run216 metadata report changed")
    return info,members,generated,vcs,cm,bmeta,baseline

def review(md,g,m,scratch):
    env=g.enforce_clean_environment();must(sha(canonical(env))==md.A_ENV,"clean build environment changed")
    for name in ("git","ninja","meson","timeout"):md.local_system_tool(name)
    head,helpers=scope(md,m)
    root,src,b,meta=g.private_paths(scratch)
    info,a_members,a_generated,vcs,cm,bmeta,baseline=metadata_snapshot(md,g,m,root,src,b,meta,env)
    full=(meta/"B-commands.txt").read_bytes();dry=g.run_metadata(m,b,["-n","-v"],[B_TARGET])
    must(sha(full)==B_FULL_SHA and sha(dry)==B_DRY_SHA,"run216 B graph/dry hash changed")
    lines=md.dry_commands(dry)
    must(len(lines)==575 and sha(canonical(lines))==bmeta["after_A_line_order_sha256"],"B active order changed")
    tracked={os.fsdecode(x) for x in m.git(src,"ls-files","-z","--","shell").split(b"\0") if x}
    oldb=m.BASE_BUILD;oldsrc=m.BASE_SOURCE
    old_by_output={}
    for row in md.read_json(oldb/"compile_commands.json"):
        a=tuple(row["arguments"]) if "arguments" in row else argv(row["command"])
        if "-o" not in a:continue
        p=md.buildpath(oldb,a[a.index("-o")+1])
        must(p.is_relative_to(oldb),"baseline output escaped")
        q=p.relative_to(oldb).as_posix();must(q not in old_by_output,"duplicate baseline output");old_by_output[q]=a
    scanner_map={tuple(s["argv"]):s["sha"] for s in SCANNERS}
    seen_scan=set();generated=set();generated_compiles=set();compile_outputs=set();groups=collections.Counter()
    drivers=collections.Counter();jemalloc_rows=set();baseline_jemalloc_rows=set();external=set();compiler_rows=[];custom=[]
    baseline_mismatch=[];ordinary_sources=set();archive_members=None;vcs_seen=0
    def pth(x):return md.buildpath(b,x)
    def out(x,suffix=None):
        p=pth(x);must(p.is_relative_to(b) and p!=b and not p.exists() and not p.is_symlink(),"unexpected existing/escaped output")
        if suffix:must(p.suffix==suffix,"wrong output suffix")
        return p
    def readpath(x):
        p=pth(x)
        if p.is_relative_to(b):return p
        if p.is_relative_to(src):must(p.is_file() or p.is_dir(),"missing candidate input path")
        else:
            must(any(p.is_relative_to(base.resolve(strict=False)) for base in g.SYS_INPUT_DIRS),"unknown external compiler path")
            external.add(str(p))
        return p
    for line in lines:
        a=argv(line);must(a,"empty active command")
        if a in cm:
            lex=shlex.shlex(line,posix=True,punctuation_chars=";&|<>");lex.whitespace_split=True;lex.commenters=""
            must(not any(re.fullmatch(r"[;&|<>]+",x) for x in lex) and "$(" not in line and "$"+"{" not in line and chr(96) not in line,"compiler shell control")
            must(a[0]=="/usr/bin/ccache" and a[1] in ("cc","c++") and a.count("-c")==1 and a.count("-o")==1,
                 "unexpected wrapper/driver or multi-TU")
            drivers[a[1]]+=1
            row=cm[a];p=out(a[a.index("-o")+1],".o");file=pth(a[a.index("-c")+1])
            must(Path(row["directory"]).resolve(strict=True)==b and file==pth(row["file"]),"wrong compile DB path")
            must(p not in compile_outputs,"duplicate active compile output");compile_outputs.add(p)
            rel=p.relative_to(b).as_posix();group=p.relative_to(b).parts[0];must(group in B_GROUPS,"unneeded compilation target");groups[group]+=1
            if file.is_relative_to(b):
                must(file.suffix==".c" and not file.exists() and not file.is_symlink() and file in generated,"unknown generated C compilation")
                generated_compiles.add(file)
            else:
                must(file.is_relative_to(src/"shell") and file.is_file() and file.relative_to(src).as_posix() in tracked,"compiler source not exact tracked shell")
                ordinary_sources.add(file)
            bad=("-fplugin","-specs","--specs","-wrapper","-save-temps","-fmodule-mapper","--sysroot","-fprofile","-B","-Xlinker")
            for i,v in enumerate(a):
                must(not v.startswith(bad) and not v.startswith("@"),"unknown compiler control or response")
                if v in ("-MF","-MQ","-MT"):
                    must(i+1<len(a),"missing compiler dep output");out(a[i+1])
                if v.startswith("-MF") and v!="-MF":out(v[3:])
                if v in ("-I","-isystem","-iquote","-idirafter","-include","-imacros"):
                    must(i+1<len(a),"missing include input");readpath(a[i+1])
                elif v.startswith("-I") and v!="-I":readpath(v[2:])
                elif v.startswith("-isystem") and v!="-isystem":readpath(v[len("-isystem"):])
                elif v.startswith("/") and i>0:readpath(v)
                elif v.startswith("-D") and '="/' in v:
                    if v==g.JEMALLOC_MACRO:
                        must(group=="libnoctalia_core.a.p" and a.count(g.JEMALLOC_MACRO)==1 and a.count(g.JEMALLOC_USE)==1,
                             "named jemalloc macro outside exact core rows")
                        jemalloc_rows.add(p)
                    else:must(pth(v.split('="',1)[1].rstrip('"')).is_relative_to(root),"unknown external macro")
            prev=old_by_output.get(rel)
            if prev and g.JEMALLOC_MACRO in prev:
                must(prev.count(g.JEMALLOC_MACRO)==1 and prev.count(g.JEMALLOC_USE)==1,"wrong baseline named dependency macro")
                baseline_jemalloc_rows.add(p)
            if prev is None or m.normalize(list(a),src,b,root/"unused-prefix")!=m.normalize(list(prev),oldsrc,oldb,m.BASE_PREFIX):
                baseline_mismatch.append(rel)
            compiler_rows.append({"output":rel,"argv_sha256":sha(canonical(a))})
        elif a in scanner_map:
            must(sha(line.encode())==scanner_map[a] and a[0]=="/usr/bin/wayland-scanner" and a[1]=="private-code" and len(a)==4,
                 "scanner argv bytes changed")
            p=pth(a[2]);q=out(a[3],".c")
            key=p.relative_to(root).as_posix() if p.is_relative_to(root) else str(p)
            must(key in md.INPUTS and digest(p)==md.INPUTS[key],"scanner XML not reviewed Stage A input")
            must(q.parent==b and q not in generated,"wrong generated C location")
            generated.add(q);seen_scan.add(a);custom.append({"kind":"private-code scanner","argv":list(a),"input_sha256":md.INPUTS[key]})
        elif line==vcs:
            must(sha(line.encode())=="a91bdbc8c80477358b53afdd3e999fcc67db930612f3af71f404766805cb05f5","vcs exact repeat changed")
            vcs_seen+=1;custom.append({"kind":"exact prior vcs tag","argv":list(a)})
        elif a==("rm","-f",B_TARGET,"&&","gcc-ar","csrDT",B_TARGET,"@"+B_TARGET+".rsp"):
            must(sha(line.encode())==B_RAW_RSP_SHA and archive_members is None,"wrong/duplicate core archive rsp")
            archive=out(B_TARGET,".a");out(B_TARGET+".rsp",".rsp")
            ninja=(b/"build.ninja").read_text().splitlines()
            decl=[v for v in ninja if v.startswith("build "+B_TARGET+":")]
            must(len(decl)==1 and decl[0].split(":",1)[1].split()[0]==g.RSP_RULE,"core rsp rule changed")
            idx=[i for i,v in enumerate(ninja) if v=="rule "+g.RSP_RULE]
            must(len(idx)==1,"core rsp rule missing")
            i=idx[0]+1;rule=[]
            while i<len(ninja) and ninja[i].startswith(" "):rule.append(ninja[i].strip());i+=1
            must(rule==["command = rm -f $out && gcc-ar $LINK_ARGS $out @$out.rsp","rspfile = $out.rsp",
                        "rspfile_content = $in","description = Linking static target $out","pool = link_pool"],"rsp rule changed")
            raw=g.run_metadata(m,b,["-t","compdb","-x",g.RSP_RULE],[])
            choose=[x for x in json.loads(raw) if x.get("output") and pth(x["output"])==archive]
            must(len(choose)==1 and Path(choose[0]["directory"]).resolve(strict=True)==b,"core expansion ambiguous")
            exp=choose[0]["command"];must(sha(exp.encode())==B_RSP_EXP_SHA,"run217 expansion changed")
            ea=argv(exp);must(ea[:7]==a[:7] and len(ea[7:])==559 and all(not x.startswith("@") for x in ea[7:]),"expanded member tokens differ")
            archive_members=[out(x,".o") for x in ea[7:]]
            must(len(set(archive_members))==559 and sha(canonical([str(p.relative_to(b)) for p in archive_members]))==B_RSP_MEM_SHA,
                 "run217 ordered core object list changed")
            custom.append({"kind":"exact core static response archive","argv":list(a),"members":559,
                           "expanded_sha256":B_RSP_EXP_SHA,"members_relative_sha256":B_RSP_MEM_SHA})
        else:raise RuntimeError("unknown active Stage B command "+sha(line.encode())+" "+line[:300])
    must(len(seen_scan)==14 and generated==generated_compiles and vcs_seen==1,"wrong scanner/vcs/generated count")
    must(dict(groups)==B_GROUPS and len(compile_outputs)==559 and archive_members is not None and set(archive_members)==compile_outputs,
         "core archive members not exactly all 559 active compiler outputs")
    must(len(ordinary_sources)==bmeta["active_source_roots"]["shell"],"tracked ordinary source count changed")
    must(jemalloc_rows==baseline_jemalloc_rows,"named core jemalloc macro rows differ from baseline")
    must(not baseline_mismatch,"baseline production compiler tokens differ: count="+str(len(baseline_mismatch))+" first="+str(baseline_mismatch[:8]))
    must(m.baseline_state()==baseline,"baseline changed during B review")
    m.source_state(src)
    for tree in (src,m.BASE_SOURCE):
        must(not m.git(tree,"status","--porcelain","--untracked-files=no","--","protocol","motion"),"shared source changed")
    must(all(md.owned_file(b/k,b)==v for k,v in a_members.items()) and all(md.owned_file(b/k,b)==v for k,v in a_generated.items()),
         "Stage A thin members/generated bytes changed")
    r={"status":"STAGE_B_GRAPH_REVIEW_READY_NOT_APPROVED","candidate":g.CAND,"metadata_head":META_HEAD,
       "metadata_report_sha256":META_REPORT_SHA,"helper_head":head,"helper_hashes":helpers,"scratch":str(root),
       "execution_env_sha256":sha(canonical(env)),"stage_a":info,"baseline_hashes":baseline,
       "full_B_sha256":B_FULL_SHA,"dry_B_sha256":B_DRY_SHA,"active_commands":575,"compiled_objects":dict(groups),
       "drivers":dict(drivers),"compile_argv_manifest_sha256":sha(canonical(compiler_rows)),
       "baseline_compiler_token_matches":559,"named_jemalloc_core_count":len(jemalloc_rows),
       "external_include_paths":sorted(external),"custom":custom,"generated_count":len(generated),
       "core_members_relative_sha256":B_RSP_MEM_SHA,"approval":False}
    return r,archive_members,sorted(generated),a_members,a_generated

def main():
    p=argparse.ArgumentParser(description=__doc__);p.add_argument("--scratch-root",required=True);args=p.parse_args()
    must(sys.flags.isolated and sys.dont_write_bytecode and os.getuid()!=0,"requires nonroot Python -I -B")
    md=load_meta();g=md.load_graph();m=g.load_stage0()
    r,*_=review(md,g,m,args.scratch_root)
    print("STAGE_B_REVIEW_SHA256",sha(canonical(r)),flush=True)
    print(json.dumps(r,sort_keys=True,ensure_ascii=True),flush=True)
if __name__=="__main__":
    try:main()
    except Exception as e:
        print("HOLD_STAGE_B_REVIEW",type(e).__name__,str(e)[:900],flush=True)
        raise SystemExit(1)
