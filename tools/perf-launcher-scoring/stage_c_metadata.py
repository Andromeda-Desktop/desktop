#!/usr/bin/env python3
"""Read-only Stage C graph and dependency receipt after exact Stage B success.
No graph command execution, compiler, build, link, test, app, or installation.
"""
import argparse,collections,importlib.util,json,os,re,shlex,stat,sys
from pathlib import Path

PARENT="e0f5749998521e295263a8f9171bcd8f4a5e1f18"
PARENT_TREE="1a5676f62ed5342183a3c643e5bd6f6b59f79bf3"
V1_HEAD="37dc58daa5f0df7f55e959ce2f5f3c8fe89c2960"
V1_TREE="cc11425337b7122544bf95d3d6673fda1a531c3e"
V1_META_BLOB="daff7adc9c922a0adea0bfd0af8478b138927b06"
V1_BUILD_BLOB="d40d3dfc0e43be722726f1aadc1defefa4b25b63"
V1_BUILD_SHA="ce5ba194215cde7717c805a39d6ff5cb552697c80cca7590ff24389f1115485d"
REL="tools/perf-launcher-scoring/"
NAME="stage_c_metadata.py"
FILES=(NAME,"stage_c_build.py")
B_GRAPH_SHA="e0c81e6cbe2062b6e0299dbc65bea40c9a366f552b3ff6d76d9c21effb5d5058"
B_BUILD_SHA="e0a10ceaaff72b251fd34b61fd53e02579fb2ca90486f6c825dea90527fb8129"
B_REVIEW="2ad9dcf78b72b3452c8ec516b4376a0acc3dddffe8dd753893309d9b795fefe7"
A_MEMBERS="c3f67b5302d0bb54cb54a1076a49be3baed8066a7e28ab2a571379c075df5270"
A_GENERATED="aa0f3021db91a660da553e083300feb609d4342008028b8feee523476a25a64e"
C_TARGET="libnoctalia_cold.a"
GROUPS={"src/shell/settings/":86,"src/calendar/":17,"src/compositors/":20,"src/dbus/":11}
VENDOR_GROUPS={"libluau.a.p":59,"libmaterial_color_utilities.a.p":27}
GRAPHS={
 "C":(C_TARGET,261,"98057f43e6234d93c100a5fbf8ee1dee8751565ec5410e97d4f62f4f5639dc1a"),
 "D1":("app_provider_typo_test",1101,"758ef1b04bc2f86e5cc1b9d1f75651b2f6543a0f8eed1224ebb322bc954902ed"),
 "D2":("search_broker_test",1101,"a6d2b0b642cb1aa03d081ea1b1ef989a8b70e2bd02a5d846a911176288623882"),
 "D3":("search_ranker_test",1101,"41022d5d4a00c261d85e76a12f34a3d5a6236f69d3346a76ac612257f8ddd409"),
}

def must(v,why):
    if not v:raise RuntimeError(why)
def load_b():
    p=Path(__file__).resolve(strict=True).with_name("stage_b_graph_review.py")
    from hashlib import sha256
    must(p.resolve(strict=True)==p and p.is_file() and sha256(p.read_bytes()).hexdigest()==B_GRAPH_SHA,
         "wrong exact Stage B graph helper")
    spec=importlib.util.spec_from_file_location("stage_b_graph_exact",p)
    must(spec is not None and spec.loader is not None,"Stage B graph helper import failed")
    mod=importlib.util.module_from_spec(spec);spec.loader.exec_module(mod)
    return mod
def scope(br,m):
    root=Path(m.one_line(m.git(Path.cwd().resolve(strict=True),"rev-parse","--show-toplevel"))).resolve(strict=True)
    head=m.one_line(m.git(root,"rev-parse","HEAD"))
    must(Path(__file__).resolve(strict=True)==root/(REL+NAME),"helper path mismatch")
    must(m.one_line(m.git(root,"rev-list","--parents","-n","1",PARENT)).split()==[PARENT,br.V1_HEAD] and
         m.one_line(m.git(root,"rev-parse",PARENT+"^{tree}"))==PARENT_TREE,"Stage B reviewed helper ancestry changed")
    must(m.one_line(m.git(root,"rev-list","--parents","-n","1",V1_HEAD)).split()==[V1_HEAD,PARENT] and
         m.one_line(m.git(root,"rev-parse",V1_HEAD+"^{tree}"))==V1_TREE,"original Stage C helper ancestry changed")
    d=m.git(root,"diff-tree","--no-commit-id","--name-status","-r","-z",PARENT,V1_HEAD).split(b"\0")
    must(d[-1:]==[b""] and len(d)==5 and {(d[i],d[i+1].decode()) for i in (0,2)}==
         {(b"A",REL+name) for name in FILES},"original Stage C helper child not exact two additions")
    must(m.one_line(m.git(root,"rev-parse",V1_HEAD+":"+REL+FILES[0]))==V1_META_BLOB and
         m.one_line(m.git(root,"rev-parse",V1_HEAD+":"+REL+FILES[1]))==V1_BUILD_BLOB,
         "original Stage C helper blobs changed")
    must(m.one_line(m.git(root,"rev-list","--parents","-n","1",head)).split()==[head,V1_HEAD],
         "not exact direct original Stage C helper child")
    must(m.git(root,"diff-tree","--no-commit-id","--name-status","-r","-z",V1_HEAD,head)==
         b"M\0"+(REL+NAME).encode()+b"\0","correction not exact sole metadata modification")
    must(not m.git(root,"status","--porcelain","--untracked-files=no"),"dirty helper checkout")
    for name,expected in ((br.FILES[0],B_GRAPH_SHA),(br.FILES[1],B_BUILD_SHA)):
        p=root/(REL+name)
        must(p.resolve(strict=True)==p and p.is_file() and br.digest(p)==expected,"reviewed B helper bytes changed")
    hashes={}
    for name in FILES:
        own=root/(REL+name)
        must(own.resolve(strict=True)==own and own.is_file() and
             m.one_line(m.git(root,"hash-object","--no-filters",own))==m.one_line(m.git(root,"rev-parse","HEAD:"+REL+name)),
             "Stage C helper working bytes changed")
        hashes[name]=br.digest(own)
    must(hashes[FILES[1]]==V1_BUILD_SHA and m.one_line(m.git(root,"rev-parse","HEAD:"+REL+FILES[1]))==V1_BUILD_BLOB,
         "Stage C build helper changed")
    return head,hashes

def prior_controls(br,md,g,m,root,src,b,meta,env):
    baseline=m.baseline_state()
    must(baseline==md.read_json(meta/"receipt.json")["baseline_hashes"],"baseline changed")
    m.source_state(src)
    for tree in (src,m.BASE_SOURCE):
        must(not m.git(tree,"status","--porcelain","--untracked-files=no","--","protocol","motion"),"shared source dirty")
    must(br.canonical(m.aliases(src))==br.canonical(md.read_json(meta/"aliases.json")),"source aliases changed")
    for rel,h in md.CONTROL.items():
        p=root/rel;must(p.resolve(strict=True)==p and p.is_relative_to(root) and br.digest(p)==h,"reviewed control changed "+rel)
    for rel,h in md.INPUTS.items():
        p=Path(rel) if rel.startswith("/") else root/rel
        must(p.resolve(strict=True)==p and br.digest(p)==h,"reviewed generator input changed "+rel)
    for name,h in md.TOOLS.items():
        p=Path(name);st=p.stat()
        must(p.resolve(strict=True)==p and p.is_relative_to(Path("/usr/bin")) and stat.S_ISREG(st.st_mode) and
             st.st_uid==0 and not st.st_mode&0o022 and br.digest(p)==h,"reviewed tool changed "+name)
    must(g.check_jemalloc()["sha256"]=="a3ba8139eebaa5bec5ff2185d2688a8552e8014a397ef130af523be09b239909","named dependency changed")
    info,a_members,a_gen,a_lines,vcs,cm=md.read_stage_a(g,m,root,src,b,meta,env)
    must(info["all_member_sha256"]==A_MEMBERS and info["generated_sha256"]==A_GENERATED,"run216 A member/generated receipt changed")
    return baseline,info,a_members,a_gen,a_lines,vcs,cm

def response_members(br,md,g,m,b,target,a,full_line):
    must(len(a)>=8 and tuple(a[:7])==("rm","-f",target,"&&","gcc-ar","csrDT",target),"unexpected archive compound")
    record={"line_sha256":br.sha(full_line.encode()),"argv":list(a[:7]),"tokens":len(a),"response":False}
    if a[7:]==("@"+target+".rsp",):
        ninja=(b/"build.ninja").read_text().splitlines()
        decl=[v for v in ninja if v.startswith("build "+target+":")]
        must(len(decl)==1 and decl[0].split(":",1)[1].split()[0]==g.RSP_RULE,"archive response rule changed")
        idx=[i for i,v in enumerate(ninja) if v=="rule "+g.RSP_RULE]
        must(len(idx)==1,"archive response rule missing")
        i=idx[0]+1;rule=[]
        while i<len(ninja) and ninja[i].startswith(" "):rule.append(ninja[i].strip());i+=1
        must(rule==["command = rm -f $out && gcc-ar $LINK_ARGS $out @$out.rsp","rspfile = $out.rsp",
                    "rspfile_content = $in","description = Linking static target $out","pool = link_pool"],"archive response rule changed")
        raw=g.run_metadata(m,b,["-t","compdb","-x",g.RSP_RULE],[])
        rows=[x for x in json.loads(raw) if x.get("output") and md.buildpath(b,x["output"])==b/target]
        must(len(rows)==1 and Path(rows[0]["directory"]).resolve(strict=True)==b,"ambiguous response expansion")
        exp=rows[0]["command"];ea=br.argv(exp);must(ea[:7]==a[:7],"archive expansion prefix changed")
        tokens=ea[7:];record.update(response=True,expanded_sha256=br.sha(exp.encode()))
    else:tokens=a[7:]
    must(tokens and all(not t.startswith("@") for t in tokens),"unknown nested archive response")
    paths=[md.buildpath(b,t) for t in tokens]
    must(all(p.is_relative_to(b) and p.suffix==".o" for p in paths) and len(set(paths))==len(paths),
         "archive member escaped or repeated")
    record.update(member_count=len(paths),member_order_sha256=br.sha(br.canonical([str(p.relative_to(b)) for p in paths])))
    return paths,record

def b_manifest(br,md,g,m,root,src,b,meta,env,a_info,a_lines,cm,expected_receipt):
    receipt=md.read_json(meta/"stage-b-build-receipt.json")
    must(br.sha(br.canonical(receipt))==expected_receipt,"Stage B exact build receipt digest mismatch")
    must(receipt["status"]=="STAGE_B_BUILD_ONLY_OK" and receipt["helper_head"]==PARENT and receipt["candidate"]==g.CAND and
         receipt["review_sha256"]==B_REVIEW and receipt["execution_env_sha256"]==md.A_ENV and receipt["exit"]==0 and
         receipt["baseline_unchanged"] and receipt["stage_a_unchanged"] and receipt["core_member_count"]==559 and
         receipt["generated_count"]==14 and br.digest(meta/"stage-b-build.log")==receipt["build_log_sha256"],
         "Stage B exact successful receipt mismatch")
    full=(meta/"B-commands.txt").read_bytes()
    must(br.sha(full)==br.B_FULL_SHA and g.run_metadata(m,b,["-t","commands"],[br.B_TARGET])==full,"B full graph changed")
    b_lines=md.commands(full);must(len(b_lines)==614,"B full count changed")
    objects=set();generated=set();expected_scanners={tuple(row["argv"]):row["sha"] for row in br.SCANNERS}
    files=set();archive=None
    for line in b_lines:
        a=br.argv(line)
        if a in cm:
            p=md.output_of_compile(b,a);must(p not in objects,"duplicate exact B object")
            objects.add(p)
        elif a in expected_scanners:
            must(br.sha(line.encode())==expected_scanners[a],"B scanner line changed")
            p=md.buildpath(b,a[3]);must(p.is_relative_to(b) and p not in generated,"B generated output mismatch")
            generated.add(p);files.add(a)
        elif a==("rm","-f",br.B_TARGET,"&&","gcc-ar","csrDT",br.B_TARGET,"@"+br.B_TARGET+".rsp"):
            must(archive is None and br.sha(line.encode())==br.B_RAW_RSP_SHA,"B archive raw changed")
            archive,rec=response_members(br,md,g,m,b,br.B_TARGET,a,line)
            must(rec["expanded_sha256"]==br.B_RSP_EXP_SHA and rec["member_order_sha256"]==br.B_RSP_MEM_SHA,"B exact ordered response changed")
        else:must(line in a_lines,"unexpected retained B graph command")
    must(len(objects)==559 and archive is not None and len(archive)==559 and set(archive)==objects and
         len(generated)==14 and files==set(expected_scanners),"B exact member/generator union changed")
    p=b/br.B_TARGET;must(md.owned_file(p,b)==receipt["core_archive"],"B archive bytes changed")
    with p.open("rb") as f:must(f.read(8)==b"!<thin>\n","B archive not thin")
    table,ident=md.run_ar_table(p,env);must(ident==a_info["ar_table_tool"],"archive metadata tool changed")
    actual=[]
    for x in table:
        q=Path(x);opts={q.resolve(strict=False)} if q.is_absolute() else {(b/q).resolve(strict=False),(p.parent/q).resolve(strict=False)}
        found=opts & objects;must(len(found)==1,"unexpected B thin member");actual.append(next(iter(found)))
    must(actual==archive,"B ordered thin archive table changed")
    members={x.relative_to(b).as_posix():md.owned_file(x,b) for x in archive}
    gen={x.relative_to(b).as_posix():md.owned_file(x,b) for x in sorted(generated)}
    must(br.sha(br.canonical(members))==receipt["core_members_sha256"] and sum(x["bytes"] for x in members.values())==receipt["core_member_bytes"] and
         br.sha(br.canonical(gen))==receipt["generated_sha256"],"B build member/generated bytes changed")
    return receipt,members,gen,set(b_lines),objects

def graph_data(br,md,g,m,b,meta,group):
    target,count,h=GRAPHS[group]
    full=(meta/(group+"-commands.txt")).read_bytes()
    must(br.sha(full)==h and g.run_metadata(m,b,["-t","commands"],[target])==full,"retained "+group+" full graph changed")
    lines=md.commands(full);must(len(lines)==count,"retained graph command count changed "+group)
    dry_data=g.run_metadata(m,b,["-n","-v"],[target]);dry=md.dry_commands(dry_data)
    original=md.dry_commands((meta/(group+"-dry.txt")).read_bytes())
    must(not collections.Counter(dry)-collections.Counter(lines) and not collections.Counter(dry)-collections.Counter(original),
         "unexpected active graph command "+group)
    return lines,dry,dry_data

def classify_c(br,md,g,m,root,src,b,meta,cm,a_lines,b_lines,vcs,b_objects):
    full,dry,raw=graph_data(br,md,g,m,b,meta,"C")
    must(len(dry)>0 and set(dry)&(a_lines|b_lines)<={vcs},"C would rebuild a reviewed prior command")
    old_rows={}
    for row in md.read_json(m.BASE_BUILD/"compile_commands.json"):
        a=tuple(row["arguments"]) if "arguments" in row else br.argv(row["command"])
        if "-o" not in a:continue
        p=md.buildpath(m.BASE_BUILD,a[a.index("-o")+1]);must(p.is_relative_to(m.BASE_BUILD),"baseline output escaped")
        k=p.relative_to(m.BASE_BUILD).as_posix();must(k not in old_rows,"duplicate baseline output");old_rows[k]=a
    tracked={os.fsdecode(x) for x in m.git(src,"ls-files","-z","--","shell").split(b"\0") if x}
    counts=collections.Counter();objects=set();sources=set();rows=[];archive=None;ar_rec=None;vcs_seen=0
    vendor={p for p in b_objects if p.relative_to(b).parts[0] in VENDOR_GROUPS}
    must(collections.Counter(p.relative_to(b).parts[0] for p in vendor)==VENDOR_GROUPS,"B vendor objects differ")
    for line in dry:
        a=br.argv(line)
        if a in cm:
            lex=shlex.shlex(line,posix=True,punctuation_chars=";&|<>");lex.whitespace_split=True;lex.commenters=""
            must(not any(re.fullmatch(r"[;&|<>]+",x) for x in lex) and "$(" not in line and "$"+"{" not in line and chr(96) not in line,"C compiler shell control")
            must(a[:2]==("/usr/bin/ccache","c++") and a.count("-c")==a.count("-o")==1 and a.count("-Os")==1,
                 "unexpected C compiler wrapper/flags")
            p=md.output_of_compile(b,a);q=md.buildpath(b,a[a.index("-c")+1]);r=cm[a]
            must(Path(r["directory"]).resolve(strict=True)==b and md.buildpath(b,r["file"])==q,"C compiler DB path mismatch")
            must(p.relative_to(b).parts[0]=="libnoctalia_cold.a.p" and not p.exists() and not p.is_symlink() and p not in objects,
                 "C compile output unexpected")
            must(q.is_relative_to(src/"shell") and q.is_file() and q.relative_to(src).as_posix() in tracked and q not in sources,
                 "C compile source unexpected")
            qrel=q.relative_to(src/"shell").as_posix();d=[x for x in GROUPS if qrel.startswith(x)]
            must(len(d)==1,"C source outside exact cold directories");counts[d[0]]+=1;sources.add(q);objects.add(p)
            rel=p.relative_to(b).as_posix();prev=old_rows.get(rel)
            must(prev is not None and m.normalize(list(a),src,b,root/"unused-prefix")==m.normalize(list(prev),m.BASE_SOURCE,m.BASE_BUILD,m.BASE_PREFIX),
                 "C full baseline compiler tokens differ "+rel)
            bad=("-fplugin","-specs","--specs","-wrapper","-save-temps","-fmodule-mapper","--sysroot","-fprofile","-B","-Xlinker")
            def readpath(x):
                v=md.buildpath(b,x)
                if v.is_relative_to(b):return
                if v.is_relative_to(src):must(v.is_file() or v.is_dir(),"missing C source include")
                else:must(any(v.is_relative_to(base.resolve(strict=False)) for base in g.SYS_INPUT_DIRS),"unknown external C compiler path")
            def depout(x):
                v=md.buildpath(b,x);must(v.is_relative_to(b) and not v.exists() and not v.is_symlink(),"unexpected C dep output")
            for i,v in enumerate(a):
                must(not v.startswith(bad) and not v.startswith("@"),"unknown C compiler control/response")
                if v in ("-MF","-MQ","-MT"):
                    must(i+1<len(a),"missing C dep output");depout(a[i+1])
                if v.startswith("-MF") and v!="-MF":depout(v[3:])
                if v in ("-I","-isystem","-iquote","-idirafter","-include","-imacros"):
                    must(i+1<len(a),"missing C compiler input");readpath(a[i+1])
                elif v.startswith("-I") and v!="-I":readpath(v[2:])
                elif v.startswith("-isystem") and v!="-isystem":readpath(v[len("-isystem"):])
                elif v.startswith("/") and i>0:readpath(v)
                elif v.startswith("-D") and '="/' in v:
                    must(v==g.JEMALLOC_MACRO and a.count(g.JEMALLOC_MACRO)==a.count(g.JEMALLOC_USE)==1 or
                         md.buildpath(b,v.split('="',1)[1].rstrip('"')).is_relative_to(root),"unknown absolute C macro")
            rows.append({"output":rel,"source":qrel,"argv_sha256":br.sha(br.canonical(a))})
        elif line==vcs:
            must(br.sha(line.encode())=="a91bdbc8c80477358b53afdd3e999fcc67db930612f3af71f404766805cb05f5","C VCS changed")
            vcs_seen+=1
        else:
            must(archive is None and a[:7]==("rm","-f",C_TARGET,"&&","gcc-ar","csrDT",C_TARGET),"unknown C command "+line[:300])
            must(not (b/C_TARGET).exists() and not (b/C_TARGET).is_symlink() and not (b/(C_TARGET+".rsp")).exists(),
                 "unexpected prior cold archive output")
            archive,ar_rec=response_members(br,md,g,m,b,C_TARGET,a,line)
    must(counts==GROUPS and len(objects)==134 and vcs_seen==1 and len(dry)==136 and archive is not None,"C source/command counts differ")
    must(set(archive)==objects|vendor and len(archive)==220,"C archive not exact 134 new cold +86 retained vendor object union")
    return {"target":C_TARGET,"full_count":len(full),"full_sha256":GRAPHS["C"][2],"active_count":len(dry),
            "dry_sha256":br.sha(raw),"active_order_sha256":br.sha(br.canonical(dry)),
            "cold_groups":dict(counts),"baseline_compiler_matches":len(rows),"compile_manifest_sha256":br.sha(br.canonical(rows)),
            "retained_vendor_member_count":len(vendor),"known_vcs_repeat_count":vcs_seen,"archive":ar_rec,"approval":False},archive,objects

def describe_d(br,md,g,m,b,meta,cm,a_lines,b_lines,c_lines,vcs):
    result={}
    for group in ("D1","D2","D3"):
        full,dry,raw=graph_data(br,md,g,m,b,meta,group)
        # D preview is not a prerequisite of the exact C-only closure.
        # Preserve the no-rebuild rule as explicit HOLD for D, with evidence;
        # neither this diagnostic nor the C build can approve or execute D.
        overlap=[line for line in dry if line in (a_lines|b_lines) and line!=vcs]
        overlap_detail=[];overlap_groups=collections.Counter()
        for line in overlap:
            a=br.argv(line);kind="UNREVIEWED_A_B_REPEAT";output=None
            if a in cm:
                kind="compile_db";output=md.output_of_compile(b,a).relative_to(b).as_posix()
                label=output.split("/",1)[0]
            elif len(a)>=7 and a[0:2]==("rm","-f") and a[3:5]==("&&","gcc-ar"):
                kind="archive";output=a[2];label=output
            elif len(a)==4 and Path(a[0]).name=="wayland-scanner":
                kind="scanner";output=a[3];label=output
            else:label=Path(a[0]).name if a else "empty"
            overlap_groups[kind+":"+label]+=1
            overlap_detail.append({"kind":kind,"output":output,"in_A":line in a_lines,"in_B":line in b_lines,
                        "tokens":len(a),"line_sha256":br.sha(line.encode()),
                        "argv_first":list(a[:8]),"argv_last":list(a[-4:])})
        d_status="HOLD_D_PRIOR_COMMAND_OVERLAP" if overlap else "D_PREVIEW_ONLY_UNAPPROVED"
        target=GRAPHS[group][0]
        must(not (b/target).exists() and not (b/target).is_symlink(),"future native test already exists")
        residual=[x for x in dry if x not in c_lines]
        detail=[]
        for line in residual:
            a=br.argv(line);detail.append({"kind":"compile_db" if a in cm else "UNREVIEWED",
                     "tokens":len(a),"line_sha256":br.sha(line.encode()),
                     "argv_first":list(a[:8]),"argv_last":list(a[-4:])})
        result[group]={"status":d_status,"target":target,"full_count":len(full),"full_sha256":GRAPHS[group][2],
                       "unexpected_prior_overlap_count":len(overlap),"prior_overlap_groups":dict(overlap_groups),
                       "prior_overlap_summary_sha256":br.sha(br.canonical(overlap_detail)),
                       "prior_overlap_summary":overlap_detail[:20],
                       "post_B_dry_count":len(dry),"post_B_dry_sha256":br.sha(raw),
                       "outside_current_C_full_count":len(residual),"residual_summary":detail[:20],"approval":False}
    return result

def review(br,md,g,m,scratch,b_receipt):
    env=g.enforce_clean_environment();must(br.sha(br.canonical(env))==md.A_ENV,"clean environment changed")
    for name in ("git","ninja","meson","timeout"):md.local_system_tool(name)
    head,helper_hashes=scope(br,m);root,src,b,meta=g.private_paths(scratch)
    baseline,ainfo,am,ag,al,vcs,cm=prior_controls(br,md,g,m,root,src,b,meta,env)
    rec,bm,bg,bl,bo=b_manifest(br,md,g,m,root,src,b,meta,env,ainfo,al,cm,b_receipt)
    c,archive,objects=classify_c(br,md,g,m,root,src,b,meta,cm,al,bl,vcs,bo)
    d=describe_d(br,md,g,m,b,meta,cm,al,bl,set(md.commands((meta/"C-commands.txt").read_bytes())),vcs)
    for manifest in (am,ag,bm,bg):
        must(all(md.owned_file(b/k,b)==v for k,v in manifest.items()),"prior exact artifact bytes changed during metadata review")
    must(all(md.owned_file(b/k,b)==v for k,v in md.A_ARTIFACTS.items()) and md.owned_file(b/br.B_TARGET,b)==rec["core_archive"],
         "prior archive bytes changed during metadata review")
    must(m.baseline_state()==baseline,"baseline changed during metadata review")
    must(g.check_jemalloc()["sha256"]=="a3ba8139eebaa5bec5ff2185d2688a8552e8014a397ef130af523be09b239909","named dependency changed")
    for rel,h in md.CONTROL.items():must(br.digest(root/rel)==h,"prior control changed during metadata review")
    m.source_state(src)
    for tree in (src,m.BASE_SOURCE):
        must(not m.git(tree,"status","--porcelain","--untracked-files=no","--","protocol","motion"),"shared source changed")
    report={"status":"STAGE_C_METADATA_READY_NOT_APPROVED","candidate":g.CAND,"helper_head":head,
            "scratch":str(root),"helper_hashes":helper_hashes,"stage_b_head":PARENT,"stage_b_review_sha256":B_REVIEW,
            "stage_b_receipt_canonical_sha256":b_receipt,"execution_env_sha256":md.A_ENV,
            "baseline_hashes":baseline,"stage_a":ainfo,"stage_b":rec,"stage_c":c,"stage_d_preview":d,"approval":False}
    return report,archive,objects,am,ag,bm,bg

def main():
    p=argparse.ArgumentParser(description=__doc__);p.add_argument("--scratch-root",required=True)
    p.add_argument("--stage-b-receipt-sha256",required=True);a=p.parse_args()
    must(sys.flags.isolated and sys.dont_write_bytecode and os.getuid()!=0,"requires nonroot Python -I -B")
    must(re.fullmatch(r"[0-9a-f]{64}",a.stage_b_receipt_sha256) is not None,"invalid approved B receipt digest")
    br=load_b();md=br.load_meta();g=md.load_graph();m=g.load_stage0()
    r,*_=review(br,md,g,m,a.scratch_root,a.stage_b_receipt_sha256)
    print("STAGE_C_METADATA_SHA256",br.sha(br.canonical(r)),flush=True)
    print(json.dumps(r,sort_keys=True,ensure_ascii=True),flush=True)
if __name__=="__main__":
    try:main()
    except Exception as e:
        print("HOLD_STAGE_C_METADATA",type(e).__name__,str(e)[:900],flush=True)
        raise SystemExit(1)
