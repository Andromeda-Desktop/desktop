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
V1_HEAD="1adf5bc703f8793e0de0e98dc8982eebb22e6cf3"
V2_HEAD="cdb339275c90c2ba0444c1f18fc32004705ea82a"
V3_HEAD="b082295aa8592a26bddf5b3201d0e5f56ee829a4"
V3_BLOBS={"stage_a_graph_review.py":"49c7dde3252d2d26f0dbfd7d842f3cdfa988c087",
          "stage_a_build.py":"99050c179fca92f7fd6033b53bc4727838c22aaa"}
MOTION_CPP="motion/desk_motion.cpp"
MOTION_BLOB="9a5e73648e33b2c72176eb04c7152a7921872404"
JEMALLOC_MACRO='-DNOCTALIA_JEMALLOC_PATH="/usr/lib/libjemalloc.so.2"'
JEMALLOC_USE="-DNOCTALIA_USE_JEMALLOC=1"
JEMALLOC_LINK="/usr/lib/libjemalloc.so.2"
MOTION_ALIAS_BLOB="6dcfe9747ce824101ec249aac5cdaae06122d94c"
MOTION_SHA256="809533c2deaa6f2de4b16f684e6b13f74b0f045778bc08efebb6d89532b5ba62"
# Run209 independently verified the configured named host dependency only.
JEMALLOC_PIN=("/usr/lib/libjemalloc.so.2",957440,"a3ba8139eebaa5bec5ff2185d2688a8552e8014a397ef130af523be09b239909")
BASE_COMPILE_SHA256="7217c4d3e1398a8520d0deb25a90694a108d7828e5342b44ec689793859f9787"
CAND_COMPILE_SHA256="9e3a418d7bb32143da6b6f2d3de5cf179044568a18b71add81390aa1cdc02ffa"
V2_BLOBS={"stage_a_graph_review.py":"c90a151e2748729c59079a09ca72c83771109501",
          "stage_a_build.py":"478199e16187e018992d7a811c6bf1d64c0c44e1"}
V1_BLOBS={"stage_a_graph_review.py":"feb7120f6ca32655dd3d043a2e7d5de034c50913",
          "stage_a_build.py":"72705771849955649b526b32937c68502a64f234"}
A_COMMANDS_SHA256="c112ef05864da0f23c082d3c1ab2901de6ff1ae14600830413a6f4ca4c53140e"
A_DRY_SHA256="75e66e08932edcf3bfc20b512aa79dfbca9d489ec08ee5d6be207f2966d95283"
A_NINJA_SHA256="050be19ff3679d90b0ee527f38b5d5f35a10ad6814a2eccf041d0e6bef833a4d"
RSP_ARCHIVE="subprojects/libdesk-ui/libdesk_ui.a"
RSP_TOKEN="@subprojects/libdesk-ui/libdesk_ui.a.rsp"
RSP_RAW_SHA256="89281dfed6c36edc3e6f68061ccde1ad00d6ce51474c1f723b842016284eb028"
RSP_EXPANDED_SHA256="2eb9c485af7f2b0fd51232995903b0dccfc6a5f764782c4d4657e1d8c41adf6e"
RSP_RULE="STATIC_LINKER_RSP"
EXPECTED_MEMBER_COUNTS={RSP_ARCHIVE:241,"subprojects/libdesk-system/libdesk_system.a":70,"libnoctalia_auth_ui.a":12}
PINNED_COMPILER_TOOLS={
    "ccache":("/usr/bin/ccache",1485400,"92247b58bdeb29b7226ca0370bfa838d3d9a5bf995edccf20362d58a4a0c549c"),
    "cc":("/usr/bin/gcc",1733976,"8aac907d6fbf40394b424b5fa4a2ad1aa291dac7d3a0315c5b415c1f5ace1287"),
    "c++":("/usr/bin/c++",1738072,"f04191f6a7b2cd7d9a62e1745872b8a6088791e5af6955488c69c9b2c4668bc9"),
}
DESIGN_INPUT_BLOBS={"protocol/design-tokens.toml":"ec2a963ae8baadf68039aeb9b427eaeebde5175a",
                    "protocol/theme-vocabulary.toml":"16095ce2fbee0dede416e072afc8169bad8c01c2"}
LAYER_XML="protocol/wlr-layer-shell-unstable-v1.xml"
LAYER_BLOB="e9f27e4fdbe605f0a7014ec6194cf5dbc50d2b65"
# Exact protocol translation-unit aliases from the pinned Linux desktop toolkit/system Meson source lists.
SHARED_PROTOCOL_CPP={
    "protocol/async_file_writer.cpp":"9d1902d930d56706cff6962378c2b9db5ac48574",
    "protocol/log.cpp":"03480e2fd8b5ce3a7fd8eac866e675bbf1ab72c7",
    "protocol/dwindle_tree.cpp":"73d91aaf3378c2312785ac7770d4b27e06c1bb65",
    "protocol/glass_material.cpp":"9c5b4519e0b04c1fc6acb2a44a23ecda74e7fbdd",
    "protocol/glass_role.cpp":"27deb3979c526448140c356fbbaebcbe7f623a28",
    "protocol/i18n_catalog.cpp":"c8099db5d81e67dce6cd9bcf1c62d9783d30bbcc",
    "protocol/os_posix.cpp":"baf6764766394cbd1f1ee35b11a5971164ab663b",
    "protocol/ipc_channel.cpp":"178c2fac15554a724180349664cfba00e26bcb70",
}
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
    "gen-design-tokens.py":("45755ec0b03b104a524e3e2a5f5db6a4f3edea2b",
                            ("protocol/design-tokens.toml","protocol/theme-vocabulary.toml"),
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


def enforce_clean_environment():
    # Same outer clean env for review and build. No personal cache config,
    # remote cache/prefix or compiler overrides. Per-process only.
    allowed={"PATH","HOME","LANG","LC_ALL","GIT_NO_LAZY_FETCH","GIT_LFS_SKIP_SMUDGE","GIT_TERMINAL_PROMPT",
             "CCACHE_DISABLE","CCACHE_CONFIGPATH","GIT_OPTIONAL_LOCKS","CI","CARGO_BUILD_JOBS","CARGO_NET_OFFLINE",
             "PYTHONDONTWRITEBYTECODE"}
    must(set(os.environ)<=allowed,"call in exact env -i; unknown environment keys")
    must(os.environ.get("PATH")=="/usr/bin:/bin" and os.environ.get("LANG")=="C" and os.environ.get("LC_ALL")=="C",
         "outer local PATH/locale mismatch")
    must(os.environ.get("CCACHE_DISABLE")=="1" and os.environ.get("CCACHE_CONFIGPATH")=="/dev/null",
         "outer explicit process-only ccache disable/config isolation required")
    home=os.environ.get("HOME")
    must(home is not None and Path(home).is_absolute() and str(Path(home).resolve(strict=True))==home,"noncanonical HOME")
    env={"PATH":"/usr/bin:/bin","HOME":home,"LANG":"C","LC_ALL":"C","GIT_NO_LAZY_FETCH":"1",
         "GIT_LFS_SKIP_SMUDGE":"1","GIT_TERMINAL_PROMPT":"0","GIT_OPTIONAL_LOCKS":"0","CCACHE_DISABLE":"1",
         "CCACHE_CONFIGPATH":"/dev/null","CI":"1","CARGO_BUILD_JOBS":"2","CARGO_NET_OFFLINE":"true",
         "PYTHONDONTWRITEBYTECODE":"1"}
    os.environ.clear();os.environ.update(env)
    return env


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
    must(m.one_line(m.git(root,"rev-list","--parents","-n","1",V1_HEAD)).split()==[V1_HEAD,STAGE0_HEAD],
         "V1 not exact Stage0 child")
    old_diff=m.git(root,"diff-tree","--no-commit-id","--name-status","-r","-z",STAGE0_HEAD,V1_HEAD).split(b"\0")
    must(old_diff[-1:]==[b""] and len(old_diff)==2*len(FILES)+1 and
         {(old_diff[i],old_diff[i+1].decode("utf-8")) for i in range(0,len(old_diff)-1,2)}==
         {(b"A",REL+name) for name in FILES},"V1 original graph/build helper diff changed")
    for name,blob in V1_BLOBS.items():
        must(m.one_line(m.git(root,"rev-parse",V1_HEAD+":"+REL+name))==blob,"V1 exact source blob mismatch")
    must(m.one_line(m.git(root,"rev-list","--parents","-n","1",V2_HEAD)).split()==[V2_HEAD,V1_HEAD],
         "V2 not exact V1 child")
    v2_diff=m.git(root,"diff-tree","--no-commit-id","--name-status","-r","-z",V1_HEAD,V2_HEAD).split(b"\0")
    must(v2_diff[-1:]==[b""] and len(v2_diff)==2*len(FILES)+1 and
         {(v2_diff[i],v2_diff[i+1].decode("utf-8")) for i in range(0,len(v2_diff)-1,2)}==
         {(b"M",REL+name) for name in FILES},"V2 original two-file diff changed")
    for name,blob in V2_BLOBS.items():
        must(m.one_line(m.git(root,"rev-parse",V2_HEAD+":"+REL+name))==blob,"V2 exact source blob mismatch")
    must(m.one_line(m.git(root,"rev-list","--parents","-n","1",V3_HEAD)).split()==[V3_HEAD,V2_HEAD],
         "V3 not exact V2 child")
    v3_diff=m.git(root,"diff-tree","--no-commit-id","--name-status","-r","-z",V2_HEAD,V3_HEAD).split(b"\0")
    must(v3_diff[-1:]==[b""] and len(v3_diff)==2*len(FILES)+1 and
         {(v3_diff[i],v3_diff[i+1].decode("utf-8")) for i in range(0,len(v3_diff)-1,2)}==
         {(b"M",REL+name) for name in FILES},"V3 original two-file diff changed")
    for name,blob in V3_BLOBS.items():
        must(m.one_line(m.git(root,"rev-parse",V3_HEAD+":"+REL+name))==blob,"V3 exact source blob mismatch")
    must(m.one_line(m.git(root,"rev-list","--parents","-n","1",head)).split()==[head,V3_HEAD],
         "V4 must be an exact single child of V3 harness")
    d=m.git(root,"diff-tree","--no-commit-id","--name-status","-r","-z",V3_HEAD,head).split(b"\0")
    must(d[-1:]==[b""] and len(d)==2*len(FILES)+1,"unexpected child diff")
    found={(d[i],d[i+1].decode("utf-8")) for i in range(0,len(d)-1,2)}
    must(found=={(b"M",REL+name) for name in FILES},"unexpected V4 harness child change")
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


def check_jemalloc():
    # This named dependency is a compile-time macro string from pinned Meson
    # pkg-config logic. Read/hash the exact ordinary system file, do not load it.
    p=Path(JEMALLOC_LINK);q=p.resolve(strict=True);st=q.stat()
    name,size,expected=JEMALLOC_PIN
    must(str(q)==name and st.st_size==size and stat.S_ISREG(st.st_mode) and st.st_uid==0 and not st.st_mode&0o022,
         "run209 named jemalloc dependency identity changed")
    with q.open("rb") as f: elf=f.read(20)
    must(elf[:6]==bytes.fromhex("7f454c460201") and int.from_bytes(elf[18:20],"little")==62,
         "named library is not expected x86-64 ELF")
    must(digest(q)==expected,"run209 named jemalloc dependency bytes changed")
    return {"path":name,"bytes":size,"sha256":expected}


def auth_macro_rows(build,expected_sha):
    p=build/"compile_commands.json"
    must(digest(p)==expected_sha,"run209 pinned compile database changed")
    count=0
    for row in read_json(p):
        a=tuple(row["arguments"]) if "arguments" in row else tuple(shlex.split(row["command"],posix=True))
        if "-o" not in a: continue
        out=Path(a[a.index("-o")+1]);out=(out if out.is_absolute() else Path(row["directory"])/out).resolve(strict=False)
        if not out.is_relative_to(build/"libnoctalia_auth_ui.a.p"): continue
        must(a.count(JEMALLOC_MACRO)==1 and a.count(JEMALLOC_USE)==1,"run209 exact auth macro row changed")
        count+=1
    must(count==12,"run209 exact auth macro row count changed")
    return count


def graph_report(m,scratch):
    execution_env=enforce_clean_environment()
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
    for tree in (src,m.BASE_SOURCE):
        must(not m.git(tree,"status","--porcelain","--untracked-files=no","--","protocol","motion"),"shared protocol tracked inputs dirty")
    current_alias=m.aliases(src)
    must(current_alias==m.aliases(m.BASE_SOURCE) and
         canonical_json(current_alias)==canonical_json(read_json(safe_file(meta/"aliases.json",meta))),
         "tracked alias receipt changed")
    # Run200 independently verified physical aliases, not Contents API alias blob IDs.
    for rel,physical,expected in (("gen-design-tokens.py","protocol/gen-design-tokens.py",GENERATORS["gen-design-tokens.py"][0]),
                                  ("design-tokens.toml","protocol/design-tokens.toml",DESIGN_INPUT_BLOBS["protocol/design-tokens.toml"]),
                                  ("theme-vocabulary.toml","protocol/theme-vocabulary.toml",DESIGN_INPUT_BLOBS["protocol/theme-vocabulary.toml"]),
                                  ("wlr-layer-shell-unstable-v1.xml",LAYER_XML,LAYER_BLOB)):
        alias=src/"shell/subprojects/libdesk-ui/protocols"/rel
        must(alias.resolve(strict=True)==src/physical,"run200 canonical source alias changed: "+rel)
        verify_blob(m,src,src/physical,expected)
    # Run209 exact directory symlink and canonical shared motion source.
    alias=src/"libdesk-ui/src/motion"; alias_rel=alias.relative_to(src).as_posix()
    must(alias.is_symlink() and alias.resolve(strict=True)==src/"motion" and alias_rel in current_alias and
         current_alias[alias_rel][0]==MOTION_ALIAS_BLOB and current_alias[alias_rel][2]=="motion",
         "run209 motion alias changed")
    motion=(alias/"desk_motion.cpp").resolve(strict=True)
    must(motion==src/MOTION_CPP,"run209 canonical motion source changed")
    verify_blob(m,src,motion,MOTION_BLOB);must(digest(motion)==MOTION_SHA256,"run209 motion source bytes changed")
    jemalloc=check_jemalloc()
    auth_counts={"baseline":auth_macro_rows(m.BASE_BUILD,BASE_COMPILE_SHA256),
                 "candidate":auth_macro_rows(b,CAND_COMPILE_SHA256)}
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
    must(targets==["generated-headers",*archives] and set(archives)==set(EXPECTED_MEMBER_COUNTS),"wrong Stage A archive targets")
    must(digest(safe_file(b/"build.ninja",b))==A_NINJA_SHA256,"run203 exact Ninja plan changed")
    for p in plan["targets"].values():
        q=(b/p).resolve(strict=False)
        must(q.is_relative_to(b) and not q.exists(),"Stage0 target already built or escaped: "+p)
    cmd_data=safe_file(meta/"A-commands.txt",meta).read_bytes()
    dry_data=safe_file(meta/"A-dry.txt",meta).read_bytes()
    must(hexdigest(cmd_data)==A_COMMANDS_SHA256 and hexdigest(dry_data)==A_DRY_SHA256,"stored run199 exact graph digest changed")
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
    wrapper_counts=collections.Counter()
    jemalloc_rows=set()
    external_paths.add(jemalloc["path"])
    for name,(canonical,size,expected) in PINNED_COMPILER_TOOLS.items():
        p=Path("/usr/bin")/name; q=p.resolve(strict=True); st=q.stat()
        must(str(q)==canonical and st.st_size==size and stat.S_ISREG(st.st_mode) and st.st_uid==0 and not st.st_mode&0o022 and os.access(q,os.X_OK),
             "run200 compiler/wrapper identity changed "+name)
        must(digest(q)==expected,"run200 compiler/wrapper bytes changed "+name)
        must(Path(m.local_tool(name)).resolve(strict=True)==q,"clean PATH resolves compiler/wrapper differently "+name)
        tool_hashes[str(q)]=expected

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

    def score_rsp_members(a,line):
        # Run202/203 independently measured exactly one archive RSP rule;
        # preserve its command and expand only this exact target in metadata.
        must(a==("rm","-f",RSP_ARCHIVE,"&&","gcc-ar","csrDT",RSP_ARCHIVE,RSP_TOKEN) and
             hexdigest(line.encode())==RSP_RAW_SHA256,"unsupported response-file archive command")
        rsp=owned_output(RSP_TOKEN[1:],".rsp")
        must(not rsp.exists() and not rsp.is_symlink(),"unexpected existing response file")
        ninja_text=(b/"build.ninja").read_text().splitlines()
        decl=[v for v in ninja_text if v.startswith("build "+RSP_ARCHIVE+":")]
        must(len(decl)==1 and decl[0].split(":",1)[1].split()[0]==RSP_RULE,"archive Ninja response rule changed")
        idx=[i for i,v in enumerate(ninja_text) if v=="rule "+RSP_RULE]
        must(len(idx)==1,"missing/ambiguous response rule")
        i=idx[0]+1; rule=[]
        while i<len(ninja_text) and ninja_text[i].startswith(" "):
            rule.append(ninja_text[i].strip());i+=1
        must(rule==["command = rm -f $out && gcc-ar $LINK_ARGS $out @$out.rsp",
                   "rspfile = $out.rsp","rspfile_content = $in","description = Linking static target $out","pool = link_pool"],
             "response rule content differs from run203 reviewed rule")
        raw=run_metadata(m,b,["-t","compdb","-x",RSP_RULE],[])
        selected=[v for v in json.loads(raw) if v.get("output") and to_path(v["output"])==b/RSP_ARCHIVE]
        must(len(selected)==1 and Path(selected[0]["directory"]).resolve(strict=True)==b,
             "response expansion missing/ambiguous or wrong cwd")
        expanded=selected[0]["command"]
        must(hexdigest(expanded.encode())==RSP_EXPANDED_SHA256,"response expansion differs from run203")
        tokens=argv(expanded)
        must(tokens[:7]==a[:7] and len(tokens[7:])==EXPECTED_MEMBER_COUNTS[RSP_ARCHIVE] and
             all(not x.startswith("@") for x in tokens[7:]),"unexpected expanded response member tokens")
        return list(tokens[7:])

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
        # Run199 exact compile DB uses /usr/bin/ccache cc|c++; preserve all
        # tokens and validate both installed identities. CCACHE_DISABLE is
        # process-only, no shared cache or remote cache object execution.
        must(len(a)>2 and a[0]=="/usr/bin/ccache" and a[1] in ("cc","c++"),"unexpected compiler wrapper/driver")
        wrapper_counts[a[1]]+=1
        must(Path(row["directory"]).resolve(strict=True)==b,"unexpected compilation cwd")
        must(a.count("-c")==1 and a.count("-o")==1,"compile command not a single translation unit")
        output=owned_output(a[a.index("-o")+1],".o")
        candidate=read_path(a[a.index("-c")+1],predicted=True)
        declared=Path(row["file"])
        must(to_path(str(declared))==candidate and (candidate.is_relative_to(src) or candidate.is_relative_to(b)),
             "compile input differs from exact own source graph")
        # Build tree is physically nested in src. Test ownership of the build
        # FIRST: only absent .c paths already emitted by a classified generator
        # are valid generated compilation inputs. Existing or unknown generated
        # input is a HOLD, not a broadened source-path exemption.
        if candidate.is_relative_to(b):
            must(candidate.suffix==".c" and not candidate.exists() and not candidate.is_symlink() and
                 str(candidate) in generated_outputs,"unverified or preexisting generated C input")
            generated_inputs.add(str(candidate))
        elif candidate.is_relative_to(src):
            must(candidate.is_file(),"source compile input is not an existing file")
            if not any(candidate.is_relative_to(src/d) for d in m.SOURCE_DIRS):
                rel=candidate.relative_to(src).as_posix()
                if rel==MOTION_CPP:
                    alias=src/"libdesk-ui/src/motion"
                    must(alias.relative_to(src).as_posix() in current_alias and
                         current_alias[alias.relative_to(src).as_posix()][0]==MOTION_ALIAS_BLOB and
                         (alias/"desk_motion.cpp").resolve(strict=True)==candidate,
                         "run209 exact motion translation unit alias not verified")
                    verify_blob(m,src,candidate,MOTION_BLOB);must(digest(candidate)==MOTION_SHA256,"motion bytes changed")
                    source_hashes[str(candidate)]=MOTION_BLOB
                else:
                    expected=SHARED_PROTOCOL_CPP.get(rel)
                    must(expected is not None,"compile input outside exact known source/alias scope")
                    owner="libdesk-system" if candidate.name=="ipc_channel.cpp" else "libdesk-ui"
                    alias=src/owner/"protocols"/candidate.name
                    must(alias.is_symlink() and alias.resolve(strict=True)==candidate and alias.relative_to(src).as_posix() in current_alias,
                         "canonical shared protocol translation unit not verified tracked alias")
                    verify_blob(m,src,candidate,expected);source_hashes[str(candidate)]=expected
            ordinary_sources.add(str(candidate))
        else: raise RuntimeError("compile input outside exact source and own build")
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
                if v==JEMALLOC_MACRO:
                    # Only this exact string on the 12 auth UI compile rows,
                    # matched in both locked baseline/candidate compile DBs.
                    must(output.is_relative_to(b/"libnoctalia_auth_ui.a.p") and
                         a.count(JEMALLOC_MACRO)==1 and a.count(JEMALLOC_USE)==1,
                         "unexpected named jemalloc macro outside exact auth compile rows")
                    jemalloc_rows.add(str(output))
                else:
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
                must(to_path(a[5])==src/LAYER_XML and to_path(a[6])==b/"subprojects/libdesk-ui/wlr-layer-shell-unstable-v1-client-protocol.h","wrong exact canonical layer-shell generator paths")
                verify_blob(m,src,src/LAYER_XML,LAYER_BLOB);source_hashes[str(src/LAYER_XML)]=LAYER_BLOB
                # scan already recorded output; replace with exact full shell form for review.
                custom[-1]["kind"]="exact-layer-shell-sed";custom[-1]["argv"]=list(a)
                kind="exact-layer-shell-sed"
            elif re.fullmatch(r"python3(?:\.[0-9]+)?",name):
                tool(a[0],lambda v:bool(re.fullmatch(r"python3(?:\.[0-9]+)?",v)))
                must(len(a)>=3,"missing Python script")
                script=to_path(a[1]);spec=GENERATORS.get(script.name)
                expected_script=src/("protocol/gen-design-tokens.py" if script.name=="gen-design-tokens.py" else "libdesk-ui/protocols/"+script.name)
                must(spec is not None and script==expected_script,"unknown Python generator")
                blob,inputs,out=spec
                must(len(a)==len(inputs)+3 and tuple(to_path(x) for x in a[2:-1])==tuple(src/i for i in inputs),
                     "Python generator input or argument shape differs")
                verify_blob(m,src,script,blob);source_hashes[str(script)]=blob;hash_input(script)
                for p in inputs:
                    q=src/p;verify_blob(m,src,q,DESIGN_INPUT_BLOBS.get(p));hash_input(q)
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
                is_rsp=any(x.startswith("@") for x in a[7:])
                tokens=score_rsp_members(a,line) if is_rsp else list(a[7:])
                members=[str(owned_output(x,".o")) for x in tokens]
                must(len(members)==EXPECTED_MEMBER_COUNTS[archive.relative_to(b).as_posix()] and len(set(members))==len(members),"wrong exact archive member count or duplicates")
                archive_members[str(archive)]=members
                kind="exact-archive-rsp-expanded" if is_rsp else "exact-archive-compound"
                record={"kind":kind,"output":str(archive),"members":len(members),
                        "tool":ar,"argv_sha256":hexdigest(line.encode()),"member_list_sha256":hexdigest(canonical_json(members))}
                if is_rsp: record.update(rsp_rule=RSP_RULE,rsp_token=RSP_TOKEN,expanded_sha256=RSP_EXPANDED_SHA256)
                custom.append(record)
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
    flat=[member for values in archive_members.values() for member in values]
    if len(flat)!=len(set(flat)) or set(flat)!=ordinary_outputs or len(flat)!=sum(EXPECTED_MEMBER_COUNTS.values()):
        errors.append({"reason":"archive members do not uniquely and exactly equal all 323 Stage A compilation outputs"})
    if counts["compile"]!=sum(EXPECTED_MEMBER_COUNTS.values()) or sum(counts.values())!=EXPECTED_COUNT:
        errors.append({"reason":"Stage A classified compile or command counts differ from exact graph"})
    if len(jemalloc_rows)!=auth_counts["candidate"] or not jemalloc_rows<=ordinary_outputs:
        errors.append({"reason":"reviewed named jemalloc macro rows differ from exact 12 auth compilations"})
    if not generated_inputs<=generated_outputs:
        errors.append({"reason":"unknown generated inputs","paths":sorted(generated_inputs-generated_outputs)[:20]})
    if m.baseline_state()!=base_before:
        errors.append({"reason":"baseline changed during read-only review"})
    m.source_state(src)
    for tree in (src,m.BASE_SOURCE):
        must(not m.git(tree,"status","--porcelain","--untracked-files=no","--","protocol"),"shared protocol tracked inputs changed")
    controls={}
    for p in (b/"build.ninja",b/"compile_commands.json",b/"lazy-sonames.txt",meta/"receipt.json",meta/"target-plan.json",
              meta/"aliases.json",meta/"tool-versions.json",meta/"selected-compile-rows.json",
              *(meta/f for f in files)):
        controls[str(p)]=digest(p)
    report={"status":"HOLD_STAGE_A_GRAPH" if errors else "REVIEW_READY_NOT_APPROVED",
            "candidate":CAND,"stage0":STAGE0_HEAD,"v1_helper":V1_HEAD,"v2_helper":V2_HEAD,"v3_helper":V3_HEAD,"helper_head":head,"helper_hashes":helpers,
            "scratch":str(root),"targets":targets,"command_count":len(lines),"counts":dict(counts),
            "commands_sha256":hexdigest(cmd_data),"dry_sha256":hexdigest(dry_data),
            "command_line_hashes_sha256":hexdigest(canonical_json(commands_hashes)),
            "control_hashes":controls,"baseline_hashes":base_before,"tools":tool_hashes,
            "generator_inputs":input_hashes,"generator_blobs":source_hashes,"external_paths":sorted(external_paths),
            "named_jemalloc_dependency":jemalloc,"auth_macro_rows":auth_counts,"classified_jemalloc_auth_rows":len(jemalloc_rows),
            "ordinary_sources":len(ordinary_sources),"ordinary_outputs":len(ordinary_outputs),"verified_generated_c_inputs":len(generated_inputs),
            "ccache_disabled":os.environ.get("CCACHE_DISABLE")=="1","ccache_configpath":"/dev/null",
            "execution_env_sha256":hexdigest(canonical_json(execution_env)),"ccache_exact_driver_counts":dict(wrapper_counts),
            "ordinary_source_paths_sha256":hexdigest(canonical_json(sorted(ordinary_sources))),
            "ordinary_output_paths_sha256":hexdigest(canonical_json(sorted(ordinary_outputs))),
            "custom":custom,"errors":errors[:20],"error_count":len(errors),
            "error_reasons":dict(collections.Counter(e["reason"] for e in errors)),
            "error_digest":hexdigest(canonical_json(errors))}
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
