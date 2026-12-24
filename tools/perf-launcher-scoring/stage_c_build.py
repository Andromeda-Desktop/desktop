#!/usr/bin/env python3
"""Build only the independently reviewed exact Stage C cold archive.
No test or shell launch, installation, other target, or automatic retry.
"""
import argparse,importlib.util,json,os,re,subprocess,sys,time
from pathlib import Path

def must(v,why):
    if not v:raise RuntimeError(why)
def load_meta():
    p=Path(__file__).resolve(strict=True).with_name("stage_c_metadata.py")
    must(p.resolve(strict=True)==p and p.is_file(),"unexpected Stage C metadata helper path")
    spec=importlib.util.spec_from_file_location("stage_c_exact",p)
    must(spec is not None and spec.loader is not None,"Stage C metadata import failed")
    mod=importlib.util.module_from_spec(spec);spec.loader.exec_module(mod)
    return mod
def first_failure(log):
    with log.open(errors="replace") as f:
        for line in f:
            if re.search(r"fatal error|error:|FAILED:|ninja: error:|undefined reference",line):
                return line.strip()[:800]
    return "no matching first diagnostic; consult private build log"

def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument("--scratch-root",required=True)
    p.add_argument("--stage-b-receipt-sha256",required=True)
    p.add_argument("--approved-review-sha256",required=True)
    a=p.parse_args()
    must(sys.flags.isolated and sys.dont_write_bytecode and os.getuid()!=0,"requires nonroot Python -I -B")
    must(all(re.fullmatch(r"[0-9a-f]{64}",x) is not None for x in
             (a.stage_b_receipt_sha256,a.approved_review_sha256)),"malformed reviewed receipt digest")
    os.umask(0o077);start=time.monotonic()
    c=load_meta();br=c.load_b();md=br.load_meta();g=md.load_graph();m=g.load_stage0();m.DEADLINE=start+42*60
    report,expected_members,new_objects,am,ag,bm,bg=c.review(br,md,g,m,a.scratch_root,a.stage_b_receipt_sha256)
    actual=br.sha(br.canonical(report));print("STAGE_C_REVIEW_RECHECK_SHA256",actual,flush=True)
    must(report["status"]=="STAGE_C_METADATA_READY_NOT_APPROVED" and actual==a.approved_review_sha256,
         "independently reviewed C exact report changed")
    env=g.enforce_clean_environment()
    must(br.sha(br.canonical(env))==report["execution_env_sha256"]==md.A_ENV,"build environment changed")
    root,src,b,meta=g.private_paths(a.scratch_root)
    baseline=m.baseline_state();must(baseline==report["baseline_hashes"],"baseline changed")
    m.capacity(root.parent);m.source_state(src)
    must(not m.git(src,"status","--porcelain","--untracked-files=no","--","protocol","motion"),"shared source dirty")
    must(br.sha(g.run_metadata(m,b,["-t","commands"],[c.C_TARGET]))==report["stage_c"]["full_sha256"] and
         br.sha(g.run_metadata(m,b,["-n","-v"],[c.C_TARGET]))==report["stage_c"]["dry_sha256"],"final C graph changed")
    must(len(expected_members)==220 and len(new_objects)==134 and all(q.is_relative_to(b) for q in expected_members),
         "unexpected exact C member set")
    must(all(not q.exists() and not q.is_symlink() for q in new_objects),"unexpected existing C object")
    for rel in ("libnoctalia_cold.a","libnoctalia_cold.a.rsp","libluau.a","libmaterial_color_utilities.a",
                "app_provider_typo_test","search_broker_test","search_ranker_test","andromeda-shell","andromeda-shell.so"):
        q=b/rel;must(not q.exists() and not q.is_symlink(),"unexpected prior output "+rel)
    buildlog=meta/"stage-c-build.log";receipt=meta/"stage-c-build-receipt.json"
    must(not buildlog.exists() and not buildlog.is_symlink() and not receipt.exists() and not receipt.is_symlink(),
         "Stage C already attempted; no automatic retry")
    ninja,q,h=md.local_system_tool("ninja")
    limit=min(38*60,int(m.DEADLINE-time.monotonic())-100)
    must(limit>=60,"insufficient Stage C deadline reserve")
    cmd=[m.local_tool("timeout"),"--signal=TERM","--kill-after=30s",str(limit),
         str(ninja),"-C",str(b),"-j2",c.C_TARGET]
    print("BUILD_STAGE_C_ONLY",limit,actual,c.C_TARGET,flush=True)
    ran=time.monotonic()
    with buildlog.open("xb") as f:
        try:
            result=subprocess.run(cmd,env=env,stdout=f,stderr=subprocess.STDOUT,check=False,timeout=limit+33)
            rc=result.returncode
        except subprocess.TimeoutExpired:rc=124
    r={"status":"HOLD_STAGE_C_BUILD","candidate":g.CAND,"helper_head":report["helper_head"],"review_sha256":actual,
       "stage_b_receipt_canonical_sha256":a.stage_b_receipt_sha256,"deadline_seconds":limit,
       "elapsed_seconds":round(time.monotonic()-ran,3),"exit":rc,"execution_env_sha256":md.A_ENV,
       "build_log_sha256":md.digest(buildlog)}
    if rc:
        r["first_failure"]=first_failure(buildlog);r["baseline_unchanged"]=m.baseline_state()==baseline
        m.save_json(receipt,r);print(json.dumps(r,sort_keys=True),flush=True);return 1
    baseline2,ainfo,a2,ag2,a_lines,vcs,cm=c.prior_controls(br,md,g,m,root,src,b,meta,env)
    binfo,b2,bg2,_,_=c.b_manifest(br,md,g,m,root,src,b,meta,env,ainfo,a_lines,cm,a.stage_b_receipt_sha256)
    must(baseline2==baseline and ainfo==report["stage_a"] and binfo==report["stage_b"] and
         a2==am and ag2==ag and b2==bm and bg2==bg,"Stage C changed reviewed A/B artifacts")
    archive=b/c.C_TARGET;info=md.owned_file(archive,b)
    with archive.open("rb") as f:must(f.read(8)==b"!<thin>\n","C archive not expected thin archive")
    listing,tool=md.run_ar_table(archive,env);must(tool==ainfo["ar_table_tool"],"archive table tool changed")
    paths=[]
    exp=set(expected_members)
    for raw in listing:
        p=Path(raw);opts={p.resolve(strict=False)} if p.is_absolute() else {(b/p).resolve(strict=False),(archive.parent/p).resolve(strict=False)}
        q=opts & exp;must(len(q)==1,"unexpected C thin archive member");paths.append(next(iter(q)))
    must(paths==expected_members and len(paths)==220,"C actual thin archive ordered table differs")
    members={p.relative_to(b).as_posix():md.owned_file(p,b) for p in paths}
    new={p.relative_to(b).as_posix():md.owned_file(p,b) for p in sorted(new_objects)}
    retained={p.relative_to(b).as_posix() for p in exp-new_objects}
    must(len(members)==220 and len(new)==134 and len(retained)==86 and
         all(members[k]==bm[k] for k in retained),"C actual new/retained membership mismatch")
    for rel in ("libluau.a","libmaterial_color_utilities.a","app_provider_typo_test",
                "search_broker_test","search_ranker_test","andromeda-shell","andromeda-shell.so"):
        q=b/rel;must(not q.exists() and not q.is_symlink(),"unexpected later-stage output "+rel)
    # No test link/launch here. A fresh exact D dry graph is mandatory after this receipt.
    r.update(status="STAGE_C_BUILD_ONLY_OK",baseline_unchanged=True,stage_a_unchanged=True,stage_b_unchanged=True,
             cold_archive=info,cold_member_count=len(members),cold_member_bytes=sum(v["bytes"] for v in members.values()),
             cold_members_sha256=br.sha(br.canonical(members)),cold_new_count=len(new),
             cold_new_bytes=sum(v["bytes"] for v in new.values()),cold_new_sha256=br.sha(br.canonical(new)),
             retained_vendor_count=len(retained))
    m.save_json(receipt,r);print(json.dumps(r,sort_keys=True),flush=True);return 0
if __name__=="__main__":
    try:raise SystemExit(main())
    except Exception as e:
        print("HOLD_STAGE_C_BUILD",type(e).__name__,str(e)[:900],flush=True)
        raise SystemExit(1)
