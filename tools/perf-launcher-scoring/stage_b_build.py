#!/usr/bin/env python3
"""Build only the independently approved exact Stage B core archive.
No test or shell launch, installation, other target, or automatic resume.
"""
import argparse,importlib.util,json,os
from pathlib import Path
import re,subprocess,sys,time

def must(v,why):
    if not v:raise RuntimeError(why)
def load_review():
    p=Path(__file__).resolve(strict=True).with_name("stage_b_graph_review.py")
    must(p.resolve(strict=True)==p and p.is_file(),"unexpected review helper path")
    spec=importlib.util.spec_from_file_location("stage_b_graph_exact",p)
    must(spec is not None and spec.loader is not None,"review helper unavailable")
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
    p.add_argument("--approved-review-sha256",required=True)
    a=p.parse_args()
    must(sys.flags.isolated and sys.dont_write_bytecode and os.getuid()!=0,"requires nonroot Python -I -B")
    must(re.fullmatch(r"[0-9a-f]{64}",a.approved_review_sha256) is not None,"malformed reviewed report hash")
    os.umask(0o077);start=time.monotonic()
    br=load_review();md=br.load_meta();g=md.load_graph();m=g.load_stage0();m.DEADLINE=start+42*60
    report,expected_members,generated,a_members,a_generated=br.review(md,g,m,a.scratch_root)
    actual=br.sha(br.canonical(report));print("REVIEW_RECHECK_SHA256",actual,flush=True)
    must(report["status"]=="STAGE_B_GRAPH_REVIEW_READY_NOT_APPROVED" and actual==a.approved_review_sha256,
         "reviewed exact graph report changed")
    env=g.enforce_clean_environment()
    must(br.sha(br.canonical(env))==report["execution_env_sha256"]==md.A_ENV,"build environment differs")
    root,src,b,meta=g.private_paths(a.scratch_root)
    baseline=m.baseline_state();must(baseline==report["baseline_hashes"],"baseline changed")
    m.capacity(root.parent);m.source_state(src)
    must(not m.git(src,"status","--porcelain","--untracked-files=no","--","protocol","motion"),"shared source dirty")
    must(br.sha(g.run_metadata(m,b,["-t","commands"],[br.B_TARGET]))==br.B_FULL_SHA and
         br.sha(g.run_metadata(m,b,["-n","-v"],[br.B_TARGET]))==br.B_DRY_SHA,"final graph changed")
    for name in (br.B_TARGET,"libnoctalia_core.a.rsp","libnoctalia_cold.a","libluau.a",
                 "libmaterial_color_utilities.a","app_provider_typo_test","search_broker_test","search_ranker_test",
                 "andromeda-shell","andromeda-shell.so"):
        q=b/name
        must(not q.exists() and not q.is_symlink(),"unexpected preexisting target "+name)
    must(all(not x.exists() and not x.is_symlink() and x.is_relative_to(b) for x in expected_members+generated),
         "Stage B generated/object output already exists")
    buildlog=meta/"stage-b-build.log";receipt=meta/"stage-b-build-receipt.json"
    must(not buildlog.exists() and not buildlog.is_symlink() and not receipt.exists() and not receipt.is_symlink(),
         "Stage B already attempted; no automatic retry")
    ninja,q,h=md.local_system_tool("ninja")
    # No build other than exact core target; local cap leaves controller margin.
    limit=min(38*60,int(m.DEADLINE-time.monotonic())-100)
    must(limit>=60,"insufficient build deadline reserve")
    cmd=[m.local_tool("timeout"),"--signal=TERM","--kill-after=30s",str(limit),
         str(ninja),"-C",str(b),"-j2",br.B_TARGET]
    print("BUILD_STAGE_B_ONLY",limit,actual,br.B_TARGET,flush=True)
    ran=time.monotonic()
    with buildlog.open("xb") as f:
        try:
            r=subprocess.run(cmd,env=env,stdout=f,stderr=subprocess.STDOUT,check=False,timeout=limit+33)
            rc=r.returncode
        except subprocess.TimeoutExpired:rc=124
    result={"status":"HOLD_STAGE_B_BUILD","candidate":g.CAND,"helper_head":report["helper_head"],"review_sha256":actual,
            "deadline_seconds":limit,"elapsed_seconds":round(time.monotonic()-ran,3),"exit":rc,
            "execution_env_sha256":report["execution_env_sha256"],"build_log_sha256":md.digest(buildlog)}
    if rc:
        result["first_failure"]=first_failure(buildlog)
        result["baseline_unchanged"]=m.baseline_state()==baseline
        m.save_json(receipt,result);print(json.dumps(result,sort_keys=True),flush=True);return 1
    m.source_state(src)
    for tree in (src,m.BASE_SOURCE):
        must(not m.git(tree,"status","--porcelain","--untracked-files=no","--","protocol","motion"),"shared source changed")
    must(m.baseline_state()==baseline,"baseline changed after Stage B")
    for rel,h in md.CONTROL.items():must(md.digest(root/rel)==h,"reviewed build control changed")
    info,actual_a,actual_headers,*_=md.read_stage_a(g,m,root,src,b,meta,env)
    must(info==report["stage_a"] and actual_a==a_members and actual_headers==a_generated,
         "Stage A archive/member/generated bytes changed during B")
    archive=b/br.B_TARGET;archive_info=md.owned_file(archive,b)
    with archive.open("rb") as f:must(f.read(8)==b"!<thin>\n","Stage B archive not expected thin archive")
    listing,tool=md.run_ar_table(archive,env)
    must(tool==info["ar_table_tool"],"archive table tool changed")
    paths=[]
    for raw in listing:
        p=Path(raw)
        options={p.resolve(strict=False)} if p.is_absolute() else {(b/p).resolve(strict=False),(archive.parent/p).resolve(strict=False)}
        q=options & set(expected_members)
        must(len(q)==1,"unexpected core archive member");paths.append(next(iter(q)))
    must(paths==expected_members and len(paths)==559,"core archive ordered table differs")
    members={p.relative_to(b).as_posix():md.owned_file(p,b) for p in paths}
    gen={p.relative_to(b).as_posix():md.owned_file(p,b) for p in generated}
    must(len(members)==559 and len(gen)==14,"wrong core member/generated count")
    for name in ("libnoctalia_cold.a","libluau.a","libmaterial_color_utilities.a","app_provider_typo_test",
                 "search_broker_test","search_ranker_test","andromeda-shell","andromeda-shell.so"):
        must(not (b/name).exists(),"unexpected later-stage product/test output "+name)
    must(g.check_jemalloc()["sha256"]=="a3ba8139eebaa5bec5ff2185d2688a8552e8014a397ef130af523be09b239909","named dependency changed")
    result.update(status="STAGE_B_BUILD_ONLY_OK",baseline_unchanged=True,stage_a_unchanged=True,
                  core_archive=archive_info,core_member_count=559,core_member_bytes=sum(x["bytes"] for x in members.values()),
                  core_members_sha256=br.sha(br.canonical(members)),generated_count=14,generated_sha256=br.sha(br.canonical(gen)))
    m.save_json(receipt,result);print(json.dumps(result,sort_keys=True),flush=True)
    return 0

if __name__=="__main__":
    try:raise SystemExit(main())
    except Exception as e:
        print("HOLD_STAGE_B_BUILD",type(e).__name__,str(e)[:900],flush=True);raise SystemExit(1)
