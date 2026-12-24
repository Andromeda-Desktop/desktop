#!/usr/bin/env python3
"""Build one independently reviewed direct D test binary; never run it.
No Ninja build, revision rebuild, shell compound, deletion, install, device,
other test target, or automatic resume. Shared vendor archives are immutable.
"""
import argparse,importlib.util,json,os,re,stat,subprocess,sys,time
from pathlib import Path

def must(v,why):
    if not v:raise RuntimeError(why)
def load_d():
    p=Path(__file__).resolve(strict=True).with_name("stage_d_metadata.py")
    must(p.resolve(strict=True)==p and p.is_file(),"unexpected D metadata helper path")
    spec=importlib.util.spec_from_file_location("stage_d_exact",p)
    must(spec is not None and spec.loader is not None,"D metadata helper import unavailable")
    mod=importlib.util.module_from_spec(spec);spec.loader.exec_module(mod)
    return mod
def first_failure(log):
    with log.open(errors="replace") as f:
        for line in f:
            if re.search(r"fatal error|error:|FAILED:|undefined reference|collect2:",line):
                return line.strip()[:800]
    return "no matching first diagnostic; consult private build log"
def verify_link_inputs(br,md,b,plan):
    for raw,x in plan["system_elf_inputs"].items():
        p=Path(raw);q=p.resolve(strict=True);st=q.stat()
        must(p.is_absolute() and p.is_relative_to(Path("/usr/lib")) and q.is_relative_to(Path("/usr/lib")) and
             stat.S_ISREG(st.st_mode) and st.st_uid==0 and not st.st_mode&0o022 and
             {"resolved":str(q),"bytes":st.st_size,"sha256":br.digest(q)}==x,"reviewed installed ELF link input changed")
    for raw in plan["static_inputs_ordered"]:
        q=b/raw;must(q.resolve(strict=True)==q and q.is_relative_to(b) and q.is_file() and not q.is_symlink(),
                     "reviewed static link input escaped or absent "+raw)

def verify_vendor(br,md,b,bm,plan,env,ar_tool):
    target=plan["target"];p=b/target;info=md.owned_file(p,b)
    with p.open("rb") as f:must(f.read(8)==b"!<thin>\n","vendor output not expected thin archive")
    order=[md.buildpath(b,x) for x in plan["original_argv"][7:]]
    keys=[q.relative_to(b).as_posix() for q in order]
    must(len(order)==plan["member_count"] and len(set(order))==len(order) and
         br.sha(br.canonical(keys))==plan["member_order_sha256"] and
         br.sha(br.canonical({k:bm[k] for k in keys}))==plan["members_sha256"] and
         all(md.owned_file(q,b)==bm[k] for q,k in zip(order,keys)),"vendor exact retained member bytes changed")
    table,ident=md.run_ar_table(p,env);must(ident==ar_tool,"archive table metadata tool changed")
    actual=[];expected=set(order)
    for raw in table:
        q=Path(raw);opts={q.resolve(strict=False)} if q.is_absolute() else {(b/q).resolve(strict=False),(p.parent/q).resolve(strict=False)}
        found=opts & expected;must(len(found)==1,"unexpected vendor table path");actual.append(next(iter(found)))
    must(actual==order,"vendor ordered table differs")
    if plan["action"]=="RETAIN_PINNED":must(info==plan["existing_archive"],"retained vendor archive mutated")
    return {"archive":info,"member_count":len(order),"member_order_sha256":plan["member_order_sha256"],
            "members_sha256":plan["members_sha256"]}

def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument("--scratch-root",required=True);p.add_argument("--group",choices=("D1","D2","D3"),required=True)
    p.add_argument("--stage-c-receipt-sha256",required=True);p.add_argument("--approved-review-sha256",required=True)
    p.add_argument("--prior-d1-sha256");p.add_argument("--prior-d2-sha256");a=p.parse_args()
    must(sys.flags.isolated and sys.dont_write_bytecode and os.getuid()!=0,"requires nonroot Python -I -B")
    prior={k:v for k,v in (("D1",a.prior_d1_sha256),("D2",a.prior_d2_sha256)) if v is not None}
    must(all(re.fullmatch(r"[0-9a-f]{64}",v) is not None for v in
             (a.stage_c_receipt_sha256,a.approved_review_sha256,*prior.values())),"malformed reviewed digest")
    os.umask(0o077);start=time.monotonic()
    d=load_d();c=d.load_c();br=c.load_b();md=br.load_meta();g=md.load_graph();m=g.load_stage0();m.DEADLINE=start+42*60
    report,am,ag,bm,bg,cmap=d.review(c,br,md,g,m,a.scratch_root,a.stage_c_receipt_sha256,a.group,prior)
    actual=br.sha(br.canonical(report));print("STAGE_D_REVIEW_RECHECK_SHA256",actual,flush=True)
    must(report["status"]=="STAGE_D_DIRECT_PLAN_READY_NOT_APPROVED" and report["ordinary_ninja"]=="HOLD_D_NINJA_PRIOR_REBUILD" and
         report["selected_group"]==a.group and actual==a.approved_review_sha256,"independent exact D direct plan changed")
    env=g.enforce_clean_environment();must(br.sha(br.canonical(env))==report["execution_env_sha256"]==md.A_ENV,"clean environment changed")
    root,src,b,meta=g.private_paths(a.scratch_root)
    baseline=m.baseline_state();must(baseline==report["baseline_hashes"],"baseline changed")
    m.capacity(root.parent);m.source_state(src)
    plan=report["direct_test_plan"];target=d.TESTS[a.group][0]
    must(plan["target"]==target and plan["compile"]["output"]==target+".p/tests_"+target+".cpp.o" and
         plan["link"]["output"]==target,"exact selected direct test output differs")
    ginfo=report["graphs"][a.group]
    must(br.sha(g.run_metadata(m,b,["-t","commands"],[target]))==ginfo["full_sha256"] and
         br.sha(g.run_metadata(m,b,["-n","-v"],[target]))==ginfo["dry_sha256"],"final D graph changed")
    for name in ("ccache","c++","gcc-ar"):
        md.local_system_tool(name,md.TOOLS["/usr/bin/"+name])
    tmp=meta/("stage-"+a.group.lower()+"-tmp")
    must(str(tmp)==report["direct_tmpdir"] and tmp.is_relative_to(meta) and not tmp.exists() and not tmp.is_symlink(),
         "direct temp path differs")
    direct_env=dict(env);direct_env["TMPDIR"]=str(tmp)
    must(br.sha(br.canonical(direct_env))==report["direct_execution_env_sha256"],"reviewed direct environment changed")
    buildlog=meta/("stage-"+a.group.lower()+"-build.log");receipt=meta/("stage-"+a.group.lower()+"-build-receipt.json")
    must(not buildlog.exists() and not buildlog.is_symlink() and not receipt.exists() and not receipt.is_symlink(),
         "D group already attempted; no automatic retry")
    for rel in (plan["compile"]["output"],plan["compile"]["depfile"],target):
        q=b/rel;must(q.is_relative_to(b) and not q.exists() and not q.is_symlink(),"fresh test output required")
    orders=("libmaterial_color_utilities.a","libluau.a")
    vendors=report["direct_vendor_plans"];must(set(vendors)==set(orders),"unexpected vendor plan")
    for name in orders:
        v=vendors[name];q=b/name
        if a.group=="D1":
            must(v["action"]=="BUILD_ABSENT" and not q.exists() and not q.is_symlink() and
                 v["direct_argv"]==["/usr/bin/gcc-ar",*v["original_argv"][5:]] and
                 v["direct_argv"][1:3]==["csrDT",name],"unexpected direct vendor action")
        else:must(v["action"]=="RETAIN_PINNED" and "direct_argv" not in v,"later D cannot recreate vendors")
    tmp.mkdir(mode=0o700);st=tmp.stat()
    must(tmp.resolve(strict=True)==tmp and st.st_uid==os.getuid() and stat.S_IMODE(st.st_mode)==0o700,"private temp dir failed")
    limit=min(35*60,int(m.DEADLINE-time.monotonic())-120)
    must(limit>=60,"insufficient D deadline reserve")
    deadline=time.monotonic()+limit
    result={"status":"HOLD_STAGE_D_DIRECT_BUILD","candidate":g.CAND,"helper_head":report["helper_head"],
            "review_sha256":actual,"group":a.group,"target":target,"stage_c_receipt_canonical_sha256":a.stage_c_receipt_sha256,
            "prior_receipt_sha256s":prior,"execution_env_sha256":md.A_ENV,
            "direct_execution_env_sha256":report["direct_execution_env_sha256"],"deadline_seconds":limit,"exit":1,
            "ordinary_ninja":"HOLD_D_NINJA_PRIOR_REBUILD","test_execution":False}
    executed=[];vendor_receipts={};label="pre-build"
    def run_exact(label,argv,f):
        remaining=int(deadline-time.monotonic())
        must(remaining>=30,"insufficient direct command deadline")
        # No shell, no reinterpretation, no arbitrary command dispatch: only
        # exact reviewed archiver/compile/link argv from this selected plan.
        must(argv[0] in ("/usr/bin/gcc-ar","/usr/bin/ccache","/usr/bin/c++"),"unexpected direct tool")
        cmd=[m.local_tool("timeout"),"--signal=TERM","--kill-after=30s",str(remaining),*argv]
        f.write(("\nDIRECT "+label+" "+br.sha(br.canonical(argv))+"\n").encode());f.flush()
        ran=time.monotonic()
        try:r=subprocess.run(cmd,cwd=b,env=direct_env,stdout=f,stderr=subprocess.STDOUT,check=False,timeout=remaining+33,shell=False);rc=r.returncode
        except subprocess.TimeoutExpired:rc=124
        executed.append({"label":label,"argv_sha256":br.sha(br.canonical(argv)),"exit":rc,"elapsed_seconds":round(time.monotonic()-ran,3)})
        return rc
    try:
        with buildlog.open("xb") as f:
            for label in orders:
                v=vendors[label]
                if v["action"]=="BUILD_ABSENT":
                    result["exit"]=run_exact(label,v["direct_argv"],f)
                    must(result["exit"]==0,"direct vendor archive failed "+label)
                vendor_receipts[label]=verify_vendor(br,md,b,bm,v,env,report["stage_a"]["ar_table_tool"])
            label=target+" compile"
            comp=plan["compile"]["argv"]
            must(comp[:2]==["/usr/bin/ccache","c++"] and comp[comp.index("-o")+1]==plan["compile"]["output"],
                 "selected compiler argv differs")
            result["exit"]=run_exact(label,comp,f);must(result["exit"]==0,"selected test compile failed")
            obj=md.owned_file(b/plan["compile"]["output"],b);dep=md.owned_file(b/plan["compile"]["depfile"],b)
            label=target+" link"
            m.capacity(root.parent);verify_link_inputs(br,md,b,plan["link"])
            for name in orders:must(verify_vendor(br,md,b,bm,vendors[name],env,report["stage_a"]["ar_table_tool"])==vendor_receipts[name],
                                     "vendor archive changed before link")
            link=plan["link"]["argv"]
            must(link[:4]==["/usr/bin/c++","-o",target,plan["compile"]["output"]],"selected link argv differs")
            result["exit"]=run_exact(label,link,f);must(result["exit"]==0,"selected test link failed")
        label="post-build integrity"
        binary=md.owned_file(b/target,b);st=(b/target).stat()
        with (b/target).open("rb") as f:must(f.read(4)==b"\x7fELF","test output not ELF")
        must(st.st_mode&0o100 and md.owned_file(b/plan["compile"]["output"],b)==obj and
             md.owned_file(b/plan["compile"]["depfile"],b)==dep,"test object/depfile changed during link")
        baseline2,ainfo,a2,ag2,al,vcs,cm=c.prior_controls(br,md,g,m,root,src,b,meta,env)
        brec,b2,bg2,bl,bo=c.b_manifest(br,md,g,m,root,src,b,meta,env,ainfo,al,cm,d.B_RECEIPT)
        crec,c2,cl=d.c_manifest(c,br,md,g,m,root,src,b,meta,env,ainfo,cm,b2,bo,a.stage_c_receipt_sha256,al,bl,vcs)
        must(baseline2==baseline and ainfo==report["stage_a"] and brec==report["stage_b"] and crec==report["stage_c"] and
             a2==am and ag2==ag and b2==bm and bg2==bg and c2==cmap,"direct D changed reviewed A/B/C bytes")
        must(d.revision_evidence(br,md,g,m,src,b,ag,bm,vcs,bl)==report["revision_evidence"],"direct D changed revision evidence")
        for name in orders:must(verify_vendor(br,md,b,bm,vendors[name],env,ainfo["ar_table_tool"])==vendor_receipts[name],
                                 "vendor archive changed after link")
        verify_link_inputs(br,md,b,plan["link"])
        for group in list(d.TESTS):
            if group==a.group:continue
            other=d.TESTS[group][0]
            if group in prior:
                old=md.read_json(meta/("stage-"+group.lower()+"-build-receipt.json"))
                must(br.sha(br.canonical(old))==prior[group] and old["vendor_archives"]==vendor_receipts and
                     old["test_object"]["file"]==md.owned_file(b/old["test_object"]["path"],b) and
                     old["test_binary"]["file"]==md.owned_file(b/old["test_binary"]["path"],b) and
                     old["test_depfile"]["file"]==md.owned_file(b/old["test_depfile"]["path"],b),"earlier direct D artifact changed")
            else:
                must(not (b/other).exists() and not (b/other).is_symlink() and
                     not (b/(other+".p/tests_"+other+".cpp.o")).exists(),"unselected future D target appeared")
        for name in ("andromeda-shell","andromeda-shell.so"):
            q=b/name;must(not q.exists() and not q.is_symlink(),"unexpected shell output appeared")
        result.update(status="STAGE_D_DIRECT_BUILD_ONLY_OK",exit=0,baseline_unchanged=True,stage_a_unchanged=True,
                      stage_b_unchanged=True,stage_c_unchanged=True,vendor_archives=vendor_receipts,
                      test_object={"path":plan["compile"]["output"],"file":obj},test_depfile={"path":plan["compile"]["depfile"],"file":dep},
                      test_binary={"path":target,"file":binary})
    except Exception as e:
        result["status"]="HOLD_STAGE_D_DIRECT_BUILD"
        if result["exit"]==0:result["exit"]=1
        result["failure_stage"]=label;result["first_failure"]=str(e)[:500]
        if buildlog.is_file():result["first_compiler_diagnostic"]=first_failure(buildlog)
        result["baseline_unchanged"]=m.baseline_state()==baseline
    result.update(executed=executed,elapsed_seconds=round(time.monotonic()-start,3),build_log_sha256=md.digest(buildlog))
    m.save_json(receipt,result);print(json.dumps(result,sort_keys=True),flush=True)
    return 0 if result["status"]=="STAGE_D_DIRECT_BUILD_ONLY_OK" else 1
if __name__=="__main__":
    try:raise SystemExit(main())
    except Exception as e:
        print("HOLD_STAGE_D_DIRECT_BUILD",type(e).__name__,str(e)[:900],flush=True);raise SystemExit(1)
