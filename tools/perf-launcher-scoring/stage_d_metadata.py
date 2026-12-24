#!/usr/bin/env python3
"""Read-only post-C exact D graph, dependency, and direct-build plan.
No graph command execution, compiler, link, archive modification, test, app,
loader, device, installation, checkout or network. Ordinary D Ninja remains HOLD.
"""
import argparse,collections,hashlib,importlib.util,json,os,re,shlex,stat,sys
from pathlib import Path

PARENT="e498fb0fcadee1f71d8ee867d5fc96c20a3cef1b"
PARENT_TREE="2410dfb23b4c6b76f4d1d5b6158f957ad86fffad"
V1_HEAD="fa5242901cdd54e708c0a7c250838f64dd34a0fe"
V1_TREE="63d485dc049112527ed0a89a17e835de024de793"
V1_META_BLOB="8260025150058e291591239b193f260121ae3c40"
V1_BUILD_BLOB="175418e15e46a90759ce9a2e8c3f69f7ccaca4be"
V1_BUILD_SHA="9894763a0f97ebbba49c543db12ee67bc74d16de94fad708617bf0afbcac8e1c"
V2_HEAD="3bc8631648408356c8d1d6b5d21d0a0cffe14f1a"
V2_TREE="e7cb8ea18c1d5f6baaf9b50ccbaf5970b99f3846"
V2_META_BLOB="b776a2aebd225567c0c5bf4f2739196caebe57e0"
REL="tools/perf-launcher-scoring/"
NAME="stage_d_metadata.py"
FILES=(NAME,"stage_d_build.py")
C_META_SHA="21cf2b949d73419d3e13d5e1318805397cd6c0ab7646653db2f68fb736dea724"
C_BUILD_SHA="ce5ba194215cde7717c805a39d6ff5cb552697c80cca7590ff24389f1115485d"
C_REVIEW="84580a9211c3b34db1766619f299f6f7b3c27605f12012238930cd617ea919b4"
B_RECEIPT="3543c7a4a3592e99c142c58879dd0891a1082b7c8e3008d8c8e6758fa82e0972"
C_AR_SHA="d3fbf660013d1ddb840b37c6f78730ecf19947579d477b9574c898be73dd46db"
C_MEMBERS_SHA="67bfea038909dca7660ddcb8ac793a25d3f13c0ce64a5de5c72b1f74a5042d7a"
VCS_SHA="a91bdbc8c80477358b53afdd3e999fcc67db930612f3af71f404766805cb05f5"
CORE_INFO_SHA="586c3ab5cb39555efcbfec043aefc005a19cb3491ee3d0000b15f46dc024fa00"
CORE_INFO_OBJ="libnoctalia_core.a.p/src_core_build_info.cpp.o"
INFO_SRC="shell/src/core/build_info.cpp"
INFO_BLOB="7b976ac5d0289dfc3da3932f5cd4c4d653e943a7"
REV_SRC="shell/src/core/git_revision.h.in"
REV_BLOB="d7cf4672bfea6896511f3bb492eea8834e75d716"
VENDORS={
 "libmaterial_color_utilities.a":("libmaterial_color_utilities.a.p",27,34,"3658ca8d7bb8b1303c04d6f9592b16e75084b158f4b0886058ddf3781fedcccf"),
 "libluau.a":("libluau.a.p",59,66,"e6686517e325ba3c83f6a7251e68989123eed85a7316c9ecabf67aa30d84f064"),
}
TESTS={
 "D1":("app_provider_typo_test","829f8420a3d71bced2576095121de9b517072db3",
       "66d5342923d9877c3e4d6b27aff3f4997e3901af5de75b5dfa20caf796fdf32f",
       "696dbccde8738bed0f5dd34cdd73a2601dd909bad2ed199bb59fbe995f6874bd"),
 "D2":("search_broker_test","8ad7d814902906399c9cf8228e7cbaa93e0b8c72",
       "fa129d9643b8c4a00acf08dc4806fa74f9076e176eef009d63a51f1ec5dad5af",
       "1e7749d601dec43da3a9f00f0d6e91b6b30f3437af12944e3a61db6df08859ac"),
 "D3":("search_ranker_test","65a936ddf8bd68b3b3107b6d510e2d36f609afa8",
       "aeb584739ad76de27cb114a9782eee056e1ab1ca767801cd311b598bf35cc2b7",
       "2bc6791246741f2e8bcb9d5514e0a0c734d11ecca567b3ef64f4552dcf4d2cb9"),
}

def must(v,why):
    if not v:raise RuntimeError(why)
def load_c():
    p=Path(__file__).resolve(strict=True).with_name("stage_c_metadata.py")
    must(p.resolve(strict=True)==p and p.is_file() and hashlib.sha256(p.read_bytes()).hexdigest()==C_META_SHA,
         "wrong exact Stage C metadata helper")
    spec=importlib.util.spec_from_file_location("stage_c_exact",p)
    must(spec is not None and spec.loader is not None,"Stage C metadata import unavailable")
    mod=importlib.util.module_from_spec(spec);spec.loader.exec_module(mod)
    return mod
def scope(c,br,m):
    root=Path(m.one_line(m.git(Path.cwd().resolve(strict=True),"rev-parse","--show-toplevel"))).resolve(strict=True)
    head=m.one_line(m.git(root,"rev-parse","HEAD"))
    must(Path(__file__).resolve(strict=True)==root/(REL+NAME),"metadata helper path mismatch")
    must(m.one_line(m.git(root,"rev-list","--parents","-n","1",PARENT)).split()==[PARENT,c.V1_HEAD] and
         m.one_line(m.git(root,"rev-parse",PARENT+"^{tree}"))==PARENT_TREE,"reviewed C helper ancestry changed")
    must(m.one_line(m.git(root,"rev-list","--parents","-n","1",V1_HEAD)).split()==[V1_HEAD,PARENT] and
         m.one_line(m.git(root,"rev-parse",V1_HEAD+"^{tree}"))==V1_TREE,"original D helper ancestry changed")
    d=m.git(root,"diff-tree","--no-commit-id","--name-status","-r","-z",PARENT,V1_HEAD).split(b"\0")
    must(d[-1:]==[b""] and len(d)==5 and {(d[i],d[i+1].decode()) for i in (0,2)}==
         {(b"A",REL+name) for name in FILES},"original D helper child not exact two additions")
    must(m.one_line(m.git(root,"rev-parse",V1_HEAD+":"+REL+FILES[0]))==V1_META_BLOB and
         m.one_line(m.git(root,"rev-parse",V1_HEAD+":"+REL+FILES[1]))==V1_BUILD_BLOB,
         "original D helper blobs changed")
    must(m.one_line(m.git(root,"rev-list","--parents","-n","1",V2_HEAD)).split()==[V2_HEAD,V1_HEAD] and
         m.one_line(m.git(root,"rev-parse",V2_HEAD+"^{tree}"))==V2_TREE and
         m.one_line(m.git(root,"rev-parse",V2_HEAD+":"+REL+NAME))==V2_META_BLOB,
         "reviewed D V2 ancestry/blob changed")
    must(m.git(root,"diff-tree","--no-commit-id","--name-status","-r","-z",V1_HEAD,V2_HEAD)==
         b"M\0"+(REL+NAME).encode()+b"\0","V2 correction not sole metadata modification")
    must(m.one_line(m.git(root,"rev-list","--parents","-n","1",head)).split()==[head,V2_HEAD],
         "not exact direct reviewed D V2 child")
    must(m.git(root,"diff-tree","--no-commit-id","--name-status","-r","-z",V2_HEAD,head)==
         b"M\0"+(REL+NAME).encode()+b"\0","V3 correction not sole metadata modification")
    must(not m.git(root,"status","--porcelain","--untracked-files=no"),"dirty helper checkout")
    for name,expected in ((c.FILES[0],C_META_SHA),(c.FILES[1],C_BUILD_SHA)):
        p=root/(REL+name);must(p.resolve(strict=True)==p and p.is_file() and br.digest(p)==expected,"reviewed C helper changed")
    hashes={}
    for name in FILES:
        p=root/(REL+name)
        must(p.resolve(strict=True)==p and p.is_file() and
             m.one_line(m.git(root,"hash-object","--no-filters",p))==m.one_line(m.git(root,"rev-parse","HEAD:"+REL+name)),
             "D helper working bytes changed")
        hashes[name]=br.digest(p)
    must(hashes[FILES[1]]==V1_BUILD_SHA and m.one_line(m.git(root,"rev-parse","HEAD:"+REL+FILES[1]))==V1_BUILD_BLOB,
         "D build helper changed")
    return head,hashes

def c_manifest(c,br,md,g,m,root,src,b,meta,env,ainfo,cm,bm,bo,expected_receipt,al,bl,vcs):
    rec=md.read_json(meta/"stage-c-build-receipt.json")
    must(br.sha(br.canonical(rec))==expected_receipt and rec["status"]=="STAGE_C_BUILD_ONLY_OK" and
         rec["helper_head"]==PARENT and rec["candidate"]==g.CAND and rec["review_sha256"]==C_REVIEW and
         rec["stage_b_receipt_canonical_sha256"]==B_RECEIPT and rec["execution_env_sha256"]==md.A_ENV and
         rec["exit"]==0 and rec["baseline_unchanged"] and rec["stage_a_unchanged"] and rec["stage_b_unchanged"] and
         rec["cold_member_count"]==220 and rec["cold_new_count"]==134 and rec["retained_vendor_count"]==86 and
         br.digest(meta/"stage-c-build.log")==rec["build_log_sha256"],"exact C success receipt mismatch")
    full=(meta/"C-commands.txt").read_bytes()
    must(br.sha(full)==c.GRAPHS["C"][2] and g.run_metadata(m,b,["-t","commands"],[c.C_TARGET])==full,"C graph changed")
    lines=md.commands(full);must(len(lines)==261,"C full count changed")
    vendor={p for p in bo if p.relative_to(b).parts[0] in c.VENDOR_GROUPS}
    must(collections.Counter(p.relative_to(b).parts[0] for p in vendor)==c.VENDOR_GROUPS,"B retained vendor set changed")
    new=set();old=set();archive=None;dirs=collections.Counter()
    for line in lines:
        a=br.argv(line)
        if a in cm:
            p=md.output_of_compile(b,a)
            if p in vendor:old.add(p);continue
            q=md.buildpath(b,a[a.index("-c")+1])
            must(p.relative_to(b).parts[0]=="libnoctalia_cold.a.p" and p not in new and
                 q.is_relative_to(src/"shell") and q.is_file(),"unexpected C source/output")
            d=[x for x in c.GROUPS if q.relative_to(src/"shell").as_posix().startswith(x)]
            must(len(d)==1,"unknown C source group");dirs[d[0]]+=1;new.add(p)
        elif a[:7]==("rm","-f",c.C_TARGET,"&&","gcc-ar","csrDT",c.C_TARGET):
            must(archive is None and br.sha(line.encode())==C_AR_SHA,"C archive command changed")
            archive,record=c.response_members(br,md,g,m,b,c.C_TARGET,a,line)
            must(record["member_order_sha256"]==C_MEMBERS_SHA and not record["response"],"C ordered archive changed")
        else:must(line in (al|bl),"unknown retained C graph command")
    must(dirs==c.GROUPS and len(new)==134 and old==vendor and archive is not None and len(archive)==220 and
         set(archive)==new|vendor,"C exact source/member union changed")
    p=b/c.C_TARGET;must(md.owned_file(p,b)==rec["cold_archive"],"C archive bytes changed")
    with p.open("rb") as f:must(f.read(8)==b"!<thin>\n","C archive not thin")
    table,ident=md.run_ar_table(p,env);must(ident==ainfo["ar_table_tool"],"archive metadata tool changed")
    actual=[];expected=set(archive)
    for x in table:
        q=Path(x);opts={q.resolve(strict=False)} if q.is_absolute() else {(b/q).resolve(strict=False),(p.parent/q).resolve(strict=False)}
        found=opts & expected;must(len(found)==1,"unexpected C thin member");actual.append(next(iter(found)))
    must(actual==archive,"C exact ordered thin member table changed")
    members={q.relative_to(b).as_posix():md.owned_file(q,b) for q in archive}
    newmap={q.relative_to(b).as_posix():md.owned_file(q,b) for q in sorted(new)}
    retained={q.relative_to(b).as_posix() for q in vendor}
    must(br.sha(br.canonical(members))==rec["cold_members_sha256"] and sum(v["bytes"] for v in members.values())==rec["cold_member_bytes"] and
         br.sha(br.canonical(newmap))==rec["cold_new_sha256"] and sum(v["bytes"] for v in newmap.values())==rec["cold_new_bytes"] and
         all(members[k]==bm[k] for k in retained),"C actual member bytes changed")
    return rec,members,set(lines)

def revision_evidence(br,md,g,m,src,b,ag,bm,vcs,bl):
    must(br.sha(vcs.encode())==VCS_SHA and br.sha(next(x for x in bl if br.sha(x.encode())==CORE_INFO_SHA).encode())==CORE_INFO_SHA,
         "exact prior revision/build-info graph commands unavailable")
    for rel,h in ((INFO_SRC,INFO_BLOB),(REV_SRC,REV_BLOB)):
        p=src/rel;must(p.is_file() and
                       m.one_line(m.git(src,"rev-parse","HEAD:"+rel))==h and
                       m.one_line(m.git(src,"hash-object","--no-filters",p))==h,"revision source bytes changed")
    desc=m.one_line(m.git(src,"describe","--tags","--always","--dirty=-dirty","--abbrev=12"))
    must(desc==md.A_REV and ag["noctalia_git_revision.h"]["sha256"]==md.A_REV_HASH and
         md.owned_file(b/"noctalia_git_revision.h",b)==ag["noctalia_git_revision.h"] and
         md.owned_file(b/CORE_INFO_OBJ,b)==bm[CORE_INFO_OBJ],"pinned revision/header/object bytes changed")
    # Read-only Ninja dependency database and explicit edge metadata; no vcstagger execution.
    deps=g.run_metadata(m,b,["-t","deps"],[CORE_INFO_OBJ]);dep_lines=deps.decode("utf-8").splitlines()
    rev_deps=[x.strip() for x in dep_lines if x.strip().endswith("noctalia_git_revision.h")]
    must(len(rev_deps)==1,"build-info actual dependency does not uniquely name revision header")
    ninja=(b/"build.ninja").read_text().splitlines()
    edge=[]
    for target in ("noctalia_git_revision.h",CORE_INFO_OBJ,br.B_TARGET):
        rows=[x for x in ninja if x.startswith("build "+target+":")]
        must(len(rows)==1,"exact revision/core edge missing "+target)
        edge.append({"target":target,"line_sha256":br.sha(rows[0].encode()),"first_tokens":rows[0].split()[:8],
                     "last_tokens":rows[0].split()[-4:]})
    return {"revision":desc,"header":ag["noctalia_git_revision.h"],"build_info_object":bm[CORE_INFO_OBJ],
            "dependency_listing_sha256":br.sha(deps),"revision_dependency":rev_deps,"edges":edge,
            "ninja_target_approval":False}

def safe_line(br,line):
    a=br.argv(line)
    lex=shlex.shlex(line,posix=True,punctuation_chars=";&|<>");lex.whitespace_split=True;lex.commenters=""
    must(a and not any(re.fullmatch(r"[;&|<>]+",x) for x in lex) and
         "$(" not in line and "$"+"{" not in line and chr(96) not in line,"compiler/link shell control")
    return a

def inspect_test_compile(br,md,g,m,src,b,root,cm,target,blob,line,expected):
    a=safe_line(br,line)
    obj=target+".p/tests_"+target+".cpp.o";source="shell/tests/"+target+".cpp"
    p=src/source
    must(br.sha(line.encode())==expected and len(a)==96 and a in cm and a[:2]==("/usr/bin/ccache","c++") and
         a.count("-o")==1 and a.count("-c")==1 and not any(x=="-DNDEBUG" or x.startswith("-DNDEBUG=") for x in a),
         "exact test compile command/flags changed "+target)
    must(md.output_of_compile(b,a)==b/obj and md.buildpath(b,a[a.index("-c")+1])==p and
         Path(cm[a]["directory"]).resolve(strict=True)==b and md.buildpath(b,cm[a]["file"])==p,
         "exact test compile DB paths changed "+target)
    must(p.is_file() and m.one_line(m.git(src,"rev-parse","HEAD:"+source))==blob and
         m.one_line(m.git(src,"hash-object","--no-filters",p))==blob,"exact test source changed "+target)
    outdir=b/(target+".p");st=outdir.stat()
    must(outdir.resolve(strict=True)==outdir and stat.S_ISDIR(st.st_mode) and st.st_uid==os.getuid() and
         not (b/obj).exists() and not (b/obj).is_symlink(),"test object output not private/fresh")
    bad=("-fplugin","-specs","--specs","-wrapper","-save-temps","-fmodule-mapper","--sysroot","-fprofile","-B","-Xlinker")
    def readpath(x):
        q=md.buildpath(b,x)
        if q.is_relative_to(b):return
        if q.is_relative_to(src):must(q.is_file() or q.is_dir(),"missing test input")
        else:must(any(q.is_relative_to(base.resolve(strict=False)) for base in g.SYS_INPUT_DIRS),"unknown external test compiler path")
    depfiles=set()
    def depout(x):
        q=md.buildpath(b,x);must(q.is_relative_to(outdir) and not q.exists() and not q.is_symlink(),"unexpected test dep output")
        if q.suffix==".d":depfiles.add(q.relative_to(b).as_posix())
    for i,v in enumerate(a):
        must(not v.startswith(bad) and not v.startswith("@"),"unknown test compiler control/response")
        if v in ("-MF","-MT","-MQ"):
            must(i+1<len(a),"missing test dep output");depout(a[i+1])
        if v.startswith("-MF") and v!="-MF":depout(v[3:])
        if v in ("-I","-isystem","-iquote","-idirafter","-include","-imacros"):
            must(i+1<len(a),"missing test include");readpath(a[i+1])
        elif v.startswith("-I") and v!="-I":readpath(v[2:])
        elif v.startswith("-isystem") and v!="-isystem":readpath(v[len("-isystem"):])
        elif v.startswith("/") and i>0:readpath(v)
        elif v.startswith("-D") and '="/' in v:
            must(v==g.JEMALLOC_MACRO and a.count(g.JEMALLOC_MACRO)==a.count(g.JEMALLOC_USE)==1 or
                 md.buildpath(b,v.split('="',1)[1].rstrip('"')).is_relative_to(root),"unknown absolute test macro")
    must(len(depfiles)==1,"test compile must have one exact depfile")
    return {"source":source,"source_blob":blob,"output":obj,"depfile":next(iter(depfiles)),"line_sha256":expected,"argv":list(a)}

def inspect_vendor(br,md,b,bm,target,line,prior,env,ar_tool):
    prefix,n,ntokens,h=VENDORS[target];a=br.argv(line)
    must(br.sha(line.encode())==h and len(a)==ntokens and a[:7]==("rm","-f",target,"&&","gcc-ar","csrDT",target),
         "exact vendor archive compound changed")
    p=b/target
    members=[md.buildpath(b,x) for x in a[7:]]
    keys=[p.relative_to(b).as_posix() for p in members if p.is_relative_to(b)]
    expected={k for k in bm if k.startswith(prefix+"/")}
    must(len(keys)==len(members)==n and len(set(keys))==n and set(keys)==expected and all(
         p.suffix==".o" and md.owned_file(p,b)==bm[k] for p,k in zip(members,keys)),"vendor member bytes/union differ")
    order=br.sha(br.canonical(keys));member_sha=br.sha(br.canonical({k:bm[k] for k in keys}))
    plan={"target":target,"raw_line_sha256":h,"member_count":n,"member_order_sha256":order,
          "members_sha256":member_sha,"original_argv":list(a)}
    if prior is None:
        must(not p.exists() and not p.is_symlink(),"unexpected preexisting vendor archive")
        # No rm: direct archiver output is guaranteed absent.
        plan.update(action="BUILD_ABSENT",direct_argv=["/usr/bin/gcc-ar",*a[5:]])
    else:
        must(prior["archive"]==md.owned_file(p,b) and prior["member_count"]==n and
             prior["member_order_sha256"]==order and prior["members_sha256"]==member_sha,
             "prior D1 vendor archive receipt changed")
        with p.open("rb") as f:must(f.read(8)==b"!<thin>\n","prior vendor archive not thin")
        table,ident=md.run_ar_table(p,env);must(ident==ar_tool,"archive metadata tool changed")
        actual=[];expected_set=set(members)
        for x in table:
            q=Path(x);opts={q.resolve(strict=False)} if q.is_absolute() else {(b/q).resolve(strict=False),(p.parent/q).resolve(strict=False)}
            found=opts & expected_set;must(len(found)==1,"unknown prior vendor member path");actual.append(next(iter(found)))
        must(actual==members,"prior vendor ordered thin table changed")
        plan.update(action="RETAIN_PINNED",existing_archive=prior["archive"])
    return plan

def inspect_link(br,md,b,target,line,expected):
    a=safe_line(br,line);obj=target+".p/tests_"+target+".cpp.o"
    must(br.sha(line.encode())==expected and len(a)==48 and a[:4]==("c++","-o",target,obj) and
         a[4:8]==("-flto=2","-Wl,--as-needed","-Wl,--no-undefined","-Wl,-O1"),
         "exact test link command changed "+target)
    # Full bounded argv of this already-hash-pinned target, even if a later
    # argument holds. Diagnostics are not execution permission.
    print("D_EXACT_LINK_ARGV",json.dumps({"target":target,"line_sha256":expected,"argv":list(a)},sort_keys=True),flush=True)
    out=b/target;must(not out.exists() and not out.is_symlink(),"unexpected preexisting test link output")
    static={"libnoctalia_core.a","libnoctalia_cold.a","libnoctalia_auth_ui.a",
            "subprojects/libdesk-ui/libdesk_ui.a","subprojects/libdesk-system/libdesk_system.a",*VENDORS}
    seen=[];libs={};flags=[]
    for v in a[8:]:
        if v in static:
            q=md.buildpath(b,v);must(q.is_relative_to(b) and q==b/v and (v in VENDORS or q.is_file()),"static link input escaped")
            seen.append(v)
        elif v in ("-Wl,--start-group","-Wl,--end-group","-pthread","-Wl,--gc-sections","-Wl,--as-needed","-ldl","-lm"):
            flags.append(v)
        elif v.startswith("/usr/lib/") and re.fullmatch(r"/usr/lib/[-A-Za-z0-9_+.]+\.so(?:\.[0-9]+)*",v):
            q=Path(v).resolve(strict=True);st=q.stat()
            must(q.is_relative_to(Path("/usr/lib")) and stat.S_ISREG(st.st_mode) and st.st_uid==0 and not st.st_mode&0o022,
                 "unexpected installed link input "+v)
            with q.open("rb") as f:must(f.read(4)==b"\x7fELF","non-ELF installed link input requires review "+v)
            libs[v]={"resolved":str(q),"bytes":st.st_size,"sha256":br.digest(q)}
        else:raise RuntimeError("unreviewed link argument "+v)
    # Release-only project link flags are explicit in pinned shell/meson.build:49-59.
    must(flags.count("-Wl,--gc-sections")==1 and flags.count("-Wl,--as-needed")<=1,"release project link flags differ")
    # Run227 exact 48-token link line has one standard dl and math input,
    # with no custom search directory, sysroot, wrapper or response argument.
    must(flags.count("-ldl")==flags.count("-lm")==1 and
         all(a.index("-Wl,--start-group")<a.index(v)<a.index("-Wl,--end-group") for v in ("-ldl","-lm")),
         "exact standard dl/math link inputs differ")
    must(set(seen)==static and len(seen)==len(static) and flags.count("-Wl,--start-group")==flags.count("-Wl,--end-group")==1 and
         a.index("-Wl,--start-group")<min(a.index(v) for v in seen)<max(a.index(v) for v in seen)<a.index("-Wl,--end-group"),
         "exact static link closure/group differs")
    return {"output":target,"line_sha256":expected,"argv":["/usr/bin/c++",*a[1:]],"original_argv":list(a),
            "static_inputs_ordered":seen,"system_elf_inputs":libs,"flags":flags}

def read_prior_receipts(br,md,g,b,meta,head,selected,creceipt,prior_hashes):
    order=list(TESTS);wanted=order[:order.index(selected)]
    must(set(prior_hashes)==set(wanted),"prior D receipt list differs from selected order")
    reports={}
    for group in wanted:
        target=TESTS[group][0];p=meta/("stage-"+group.lower()+"-build-receipt.json");r=md.read_json(p)
        must(br.sha(br.canonical(r))==prior_hashes[group] and r["status"]=="STAGE_D_DIRECT_BUILD_ONLY_OK" and
             r["candidate"]==g.CAND and r["helper_head"]==head and r["group"]==group and r["target"]==target and
             r["stage_c_receipt_canonical_sha256"]==creceipt and r["execution_env_sha256"]==md.A_ENV and
             r["prior_receipt_sha256s"]=={q:prior_hashes[q] for q in wanted[:wanted.index(group)]} and
             r["exit"]==0 and r["baseline_unchanged"] and r["stage_a_unchanged"] and r["stage_b_unchanged"] and r["stage_c_unchanged"],
             "prior exact D receipt mismatch "+group)
        must(br.digest(meta/("stage-"+group.lower()+"-build.log"))==r["build_log_sha256"],"prior D log changed")
        obj=target+".p/tests_"+target+".cpp.o"
        must(r["test_object"]["path"]==obj and r["test_object"]["file"]==md.owned_file(b/obj,b) and
             r["test_binary"]["path"]==target and r["test_binary"]["file"]==md.owned_file(b/target,b),
             "prior D test binary/object changed")
        dep=r["test_depfile"]["path"];q=b/dep
        must(q.is_relative_to(b/(target+".p")) and q.suffix==".d" and r["test_depfile"]["file"]==md.owned_file(q,b),
             "prior D depfile changed")
        must(set(r["vendor_archives"])==set(VENDORS),"prior vendor archives incomplete")
        if reports:must(r["vendor_archives"]==reports["D1"]["vendor_archives"],"shared vendor archive receipt changed")
        reports[group]=r
    for group in order[order.index(selected):]:
        target=TESTS[group][0];p=b/target;q=b/(target+".p/tests_"+target+".cpp.o")
        must(not p.exists() and not p.is_symlink() and not q.exists() and not q.is_symlink(),"future test output already exists")
    return reports

def graph_plan(c,br,md,g,m,root,src,b,meta,cm,al,bl,cl,vcs,bm,env,ainfo,selected,prior):
    raw_reports={};vendor_plans={};test_plans={}
    held_expected={CORE_INFO_SHA,br.B_RAW_RSP_SHA}
    groups=(selected,)
    for group in groups:
        target,blob,compile_sha,link_sha=TESTS[group]
        full,dry,raw=c.graph_data(br,md,g,m,b,meta,group)
        # A retained direct vendor archive is not registered in Ninja's log.
        # If Ninja lists those exact two archive commands again, do not execute them.
        must(len(dry) in ((7,) if not prior else (5,7)),"D post-C dry command count differs "+group+":"+str(len(dry)))
        hold=[];vcs_count=0;active_vendors=set();compile=None;link=None
        for line in dry:
            h=br.sha(line.encode());a=br.argv(line)
            if line==vcs:
                must(h==VCS_SHA,"D revision metadata repeat changed");vcs_count+=1
            elif line in al|bl|cl:
                must(line in bl and h in held_expected,"D unexpected prior compile/archive repeat "+h)
                hold.append(h)
            elif len(a)>=7 and a[0:2]==("rm","-f") and a[2] in VENDORS:
                must(h==VENDORS[a[2]][3] and a[2] not in active_vendors,"unknown/duplicate active vendor archive")
                active_vendors.add(a[2])
            elif h==compile_sha:
                must(compile is None,"duplicate test compile")
                compile=inspect_test_compile(br,md,g,m,src,b,root,cm,target,blob,line,compile_sha)
            elif h==link_sha:
                must(link is None,"duplicate test link")
                link=inspect_link(br,md,b,target,line,link_sha)
            else:raise RuntimeError("unreviewed D active command "+h+" "+line[:180])
        must(len(hold)==2 and set(hold)==held_expected and vcs_count==1 and
             (active_vendors==set(VENDORS) or prior and not active_vendors) and
             compile is not None and link is not None,"D exact held and direct plan closure differs")
        for name,(_,_,_,h) in VENDORS.items():
            lines=[x for x in full if br.sha(x.encode())==h];must(len(lines)==1,"exact full vendor archive command missing")
            prev=prior["D1"]["vendor_archives"][name] if prior else None
            v=inspect_vendor(br,md,b,bm,name,lines[0],prev,env,ainfo["ar_table_tool"])
            must(name not in vendor_plans or vendor_plans[name]==v,"D vendor archive plan differs by test")
            vendor_plans[name]=v
        raw_reports[group]={"status":"HOLD_D_NINJA_PRIOR_REBUILD","target":target,"full_sha256":c.GRAPHS[group][2],
                            "full_count":len(full),"active_count":len(dry),"dry_sha256":br.sha(raw),
                            "active_order_sha256":br.sha(br.canonical(dry)),"held_repeat_sha256":hold,
                            "held_revision_sha256":VCS_SHA,"active_vendor_archive_names":sorted(active_vendors),"approval":False}
        test_plans[group]={"target":target,"compile":compile,"link":link}
    must(set(vendor_plans)==set(VENDORS),"missing reviewed vendor archive plan")
    return raw_reports,vendor_plans,test_plans[selected]

def review(c,br,md,g,m,scratch,creceipt,group,prior_hashes):
    env=g.enforce_clean_environment();must(br.sha(br.canonical(env))==md.A_ENV,"clean environment changed")
    for name in ("git","ninja","meson","timeout"):md.local_system_tool(name)
    head,helpers=scope(c,br,m);root,src,b,meta=g.private_paths(scratch)
    baseline,ainfo,am,ag,al,vcs,cm=c.prior_controls(br,md,g,m,root,src,b,meta,env)
    brec,bm,bg,bl,bo=c.b_manifest(br,md,g,m,root,src,b,meta,env,ainfo,al,cm,B_RECEIPT)
    crec,cmap,cl=c_manifest(c,br,md,g,m,root,src,b,meta,env,ainfo,cm,bm,bo,creceipt,al,bl,vcs)
    evidence=revision_evidence(br,md,g,m,src,b,ag,bm,vcs,bl)
    prior=read_prior_receipts(br,md,g,b,meta,head,group,creceipt,prior_hashes)
    graphs,vendors,test=graph_plan(c,br,md,g,m,root,src,b,meta,cm,al,bl,cl,vcs,bm,env,ainfo,group,prior)
    for manifest in (am,ag,bm,bg,cmap):must(all(md.owned_file(b/k,b)==v for k,v in manifest.items()),"prior artifacts changed during metadata review")
    must(all(md.owned_file(b/k,b)==v for k,v in md.A_ARTIFACTS.items()) and md.owned_file(b/br.B_TARGET,b)==brec["core_archive"]
         and md.owned_file(b/c.C_TARGET,b)==crec["cold_archive"],"prior archives changed during metadata review")
    must(m.baseline_state()==baseline,"baseline changed during metadata review")
    for rel,h in md.CONTROL.items():must(br.digest(root/rel)==h,"prior control changed during metadata review")
    m.source_state(src)
    for tree in (src,m.BASE_SOURCE):
        must(not m.git(tree,"status","--porcelain","--untracked-files=no","--","protocol","motion"),"shared source changed")
    tmp=meta/("stage-"+group.lower()+"-tmp")
    must(tmp.is_relative_to(meta) and not tmp.exists() and not tmp.is_symlink(),"unexpected direct private temp directory")
    direct_env=dict(env);direct_env["TMPDIR"]=str(tmp)
    report={"status":"STAGE_D_DIRECT_PLAN_READY_NOT_APPROVED","ordinary_ninja":"HOLD_D_NINJA_PRIOR_REBUILD",
            "candidate":g.CAND,"helper_head":head,"helper_hashes":helpers,"scratch":str(root),
            "stage_c_head":PARENT,"stage_c_review_sha256":C_REVIEW,"stage_c_receipt_canonical_sha256":creceipt,
            "stage_b_receipt_canonical_sha256":B_RECEIPT,"execution_env_sha256":md.A_ENV,"baseline_hashes":baseline,
            "stage_a":ainfo,"stage_b":brec,"stage_c":crec,"revision_evidence":evidence,"graphs":graphs,
            "selected_group":group,"prior_receipt_sha256s":prior_hashes,"direct_vendor_plans":vendors,"direct_test_plan":test,
            "direct_tmpdir":str(tmp),"direct_execution_env_sha256":br.sha(br.canonical(direct_env)),
            "approval":False}
    return report,am,ag,bm,bg,cmap

def main():
    p=argparse.ArgumentParser(description=__doc__);p.add_argument("--scratch-root",required=True)
    p.add_argument("--stage-c-receipt-sha256",required=True)
    p.add_argument("--group",choices=tuple(TESTS),required=True)
    p.add_argument("--prior-d1-sha256");p.add_argument("--prior-d2-sha256");a=p.parse_args()
    must(sys.flags.isolated and sys.dont_write_bytecode and os.getuid()!=0,"requires nonroot Python -I -B")
    must(re.fullmatch(r"[0-9a-f]{64}",a.stage_c_receipt_sha256) is not None,"invalid exact C receipt digest")
    c=load_c();br=c.load_b();md=br.load_meta();g=md.load_graph();m=g.load_stage0()
    prior={k:v for k,v in (("D1",a.prior_d1_sha256),("D2",a.prior_d2_sha256)) if v is not None}
    must(all(re.fullmatch(r"[0-9a-f]{64}",v) is not None for v in prior.values()),"invalid prior D receipt digest")
    r,*_=review(c,br,md,g,m,a.scratch_root,a.stage_c_receipt_sha256,a.group,prior)
    print("STAGE_D_METADATA_SHA256",br.sha(br.canonical(r)),flush=True)
    print(json.dumps(r,sort_keys=True,ensure_ascii=True),flush=True)
if __name__=="__main__":
    try:main()
    except Exception as e:
        print("HOLD_STAGE_D_METADATA",type(e).__name__,str(e)[:900],flush=True)
        raise SystemExit(1)
