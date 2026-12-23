#!/usr/bin/env python3
"""Stage A ONLY: build the three reviewed archives and generated headers.
Explicit root-reviewed graph report SHA256 required; never tests/shell launch.
"""
import argparse
import importlib.util
import json
import os
from pathlib import Path
import re
import stat
import subprocess
import sys
import time


def must(x,why):
    if not x: raise RuntimeError(why)


def graph_module():
    p=Path(__file__).resolve(strict=True).with_name("stage_a_graph_review.py")
    must(p.resolve(strict=True)==p and p.is_file(),"unexpected graph helper path")
    spec=importlib.util.spec_from_file_location("scorer_stage_a_graph_exact",p)
    must(spec is not None and spec.loader is not None,"failed to load review helper")
    mod=importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod) # main guarded; definitions only
    return mod


def first_failure(log):
    # Bounded evidence, no source contents or unrelated files read.
    with log.open(errors="replace") as f:
        for line in f:
            if re.search(r"\b(?:fatal error|error:|FAILED:|ninja: error:|undefined reference)\b",line):
                return line.strip()[:800]
    return "no matching first compiler/error diagnostic; consult private build log"


def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument("--scratch-root",required=True)
    p.add_argument("--approved-review-sha256",required=True,
                   help="exact SHA256 of the independently root-reviewed graph report; no default")
    a=p.parse_args()
    must(sys.flags.isolated and sys.dont_write_bytecode,"python3 -I -B required")
    must(re.fullmatch(r"[0-9a-f]{64}",a.approved_review_sha256) is not None,"malformed reviewed report hash")
    os.umask(0o077)
    start=time.monotonic()
    g=graph_module();m=g.load_stage0()
    # Entire allowed stage (re-review + build + cleanup) bounded.
    m.DEADLINE=start+42*60
    report=g.graph_report(m,a.scratch_root)
    actual=g.hexdigest(g.canonical_json(report))
    print("REVIEW_RECHECK_SHA256",actual,flush=True)
    must(report.get("v3_helper")==g.V3_HEAD,"build requires V4 reviewed graph provenance")
    must(report["status"]=="REVIEW_READY_NOT_APPROVED" and report["error_count"]==0,
         "unknown graph command/path remains; stop and return to reviewer")
    must(actual==a.approved_review_sha256,"reviewed graph/control files/source/tool hashes changed")
    build_env=g.enforce_clean_environment()
    must(g.hexdigest(g.canonical_json(build_env))==report["execution_env_sha256"] and report["ccache_disabled"],
         "build environment differs from reviewed disabled-cache environment")
    root,src,b,meta=g.private_paths(a.scratch_root)
    receipt=g.read_json(meta/"receipt.json")
    baseline=m.baseline_state()
    must(baseline==report["baseline_hashes"]==receipt["baseline_hashes"],"baseline changed")
    m.capacity(root.parent);m.source_state(src)
    # Exact same helpers, source and metadata reread just before invoking Ninja.
    plan=g.read_json(meta/"target-plan.json")
    archives=[plan["targets"][n] for n in g.ARCHIVE_NAMES]
    targets=report["targets"]
    must(targets==["generated-headers",*archives],"wrong reviewed target list")
    for name in plan["targets"].values():
        q=(b/name).resolve(strict=False)
        must(q.is_relative_to(b) and not q.exists(),"unexpected preexisting Stage0 output")
    must(g.run_metadata(m,b,["-t","commands"],targets)==(meta/"A-commands.txt").read_bytes(),
         "commands changed at final gate")
    must(g.run_metadata(m,b,["-n","-v"],targets)==(meta/"A-dry.txt").read_bytes(),
         "dry graph changed at final gate")
    # Root reviewed only Stage A. No retry/resume here; output must be absent.
    buildlog=meta/"stage-a-build.log";result=meta/"stage-a-build-receipt.json"
    must(not buildlog.exists() and not buildlog.is_symlink() and not result.exists() and not result.is_symlink(),
         "Stage A attempt already recorded; root must review before retry")
    ninja=Path(m.local_tool("ninja")).resolve(strict=True)
    must(ninja.is_relative_to(Path("/usr/bin")) and ninja.stat().st_uid==0 and not ninja.stat().st_mode&0o022,
         "Ninja local tool changed")
    # Up to 38 min only if review consumed sufficiently little time, with
    # final baseline verification reserve inside the 42 min stage budget.
    limit=min(38*60,int(m.DEADLINE-time.monotonic())-100)
    must(limit>=60,"insufficient safe build time remaining")
    cmd=[m.local_tool("timeout"),"--signal=TERM","--kill-after=30s",str(limit),
         str(ninja),"-C",str(b),"-j2",*targets]
    print("BUILD_STAGE_A_ONLY","deadline_seconds",limit,"review",actual,"targets",json.dumps(targets),flush=True)
    ran_at=time.monotonic()
    with buildlog.open("xb") as f:
        try:
            proc=subprocess.run(cmd,stdout=f,stderr=subprocess.STDOUT,check=False,timeout=limit+33,env=build_env)
            rc=proc.returncode
        except subprocess.TimeoutExpired:
            rc=124
    elapsed=time.monotonic()-ran_at
    status={"status":"HOLD_STAGE_A_BUILD","candidate":g.CAND,"helper_head":report["helper_head"],
            "review_sha256":actual,"execution_env_sha256":report["execution_env_sha256"],"ccache_disabled":True,"elapsed_seconds":round(elapsed,3),"deadline_seconds":limit,
            "exit":rc,"build_log_sha256":g.digest(buildlog)}
    if rc!=0:
        # No broad cleanup, no automatic retries. Partial target never accepted.
        status["first_failure"]=first_failure(buildlog)
        status["baseline_unchanged"]=m.baseline_state()==baseline
        m.save_json(result,status)
        print(json.dumps(status,sort_keys=True),flush=True)
        return 1
    must(m.baseline_state()==baseline,"baseline artifacts or metadata changed after Stage A")
    m.source_state(src)
    for tree in (src,m.BASE_SOURCE):
        must(not m.git(tree,"status","--porcelain","--untracked-files=no","--","protocol","motion"),"shared protocol/motion tracked inputs changed")
    must(g.check_jemalloc()==report["named_jemalloc_dependency"],"named reviewed jemalloc dependency changed during Stage A")
    must(g.canonical_json(m.aliases(src))==g.canonical_json(g.read_json(meta/"aliases.json")),
         "source aliases changed after Stage A")
    artifacts={}
    for name in archives:
        q=b/name
        must(q.resolve(strict=True)==q and q.is_file() and q.stat().st_uid==os.getuid()
             and not q.is_symlink(),"missing/wrong Stage A archive output")
        artifacts[name]={"sha256":g.digest(q),"bytes":q.stat().st_size}
    # No other product/test output is accepted; all untouched later stages.
    for name in plan["targets"].values():
        if name not in archives:
            must(not (b/name).exists(),"unexpected later-stage/test output")
    tag=(b/"noctalia_git_revision.h")
    must(tag.is_file() and tag.resolve(strict=True)==tag,"missing generated exact revision")
    expected=m.one_line(m.git(src/"shell","describe","--tags","--always","--dirty=-dirty","--abbrev=12"))
    must(expected and expected in tag.read_text(),"wrong generated git revision")
    # Verify build controls that should not change under ordinary Ninja stage;
    # no auto-reconfigure or altered source/dependency plan accepted.
    for path,expected_hash in report["control_hashes"].items():
        q=Path(path)
        must(q.is_relative_to(b) or q.is_relative_to(meta),"review control path outside private scope")
        must(g.digest(q)==expected_hash,"review control file changed during build")
    status.update(status="STAGE_A_BUILD_ONLY_OK",baseline_unchanged=True,artifacts=artifacts,
                  revision_header_sha256=g.digest(tag),revision=expected)
    m.save_json(result,status)
    print(json.dumps(status,sort_keys=True),flush=True)
    return 0


if __name__=="__main__":
    try: raise SystemExit(main())
    except Exception as exc:
        print("HOLD_STAGE_A_BUILD",type(exc).__name__,str(exc)[:900],flush=True)
        raise SystemExit(1)
