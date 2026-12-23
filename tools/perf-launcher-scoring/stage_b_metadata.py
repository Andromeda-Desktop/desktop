#!/usr/bin/env python3
"""Read-only Stage B metadata. No graph command execution, compiler, build,
test, application, loader, install, checkout, network, or approval.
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

PARENT="5be81ffd6c68e0e07da45855577ec11917e5b2dd"
PARENT_TREE="da915de8a5b2863650cd827a9ce07afe04ae3f2c"
REL="tools/perf-launcher-scoring/"
NAME="stage_b_metadata.py"
GRAPH_SHA="60f02ebed59fe5b890c64ce31308ba80561bd21b2e7131309fb4d44772f15c68"
BUILD_SHA="ca735f5f210d11ef363b3bb4e254e711f711e82ed3af378b4966e699e8fbd655"
GRAPH_BLOB="875500dafbe12529bc96833e2e396261b82ff0a9"
BUILD_BLOB="fecdc4595f11353fa64a8c27589226961310f791"
A_REVIEW="4abb6cf5ea63765252fdad66ed7432895acfe3080c7d64764be5d9b784412247"
A_ENV="691e8268868925aca32ca899ed75d06bad53d137a920a4b15e7f68a64dd3c522"
A_LOG="a0c6789e8d052aa4317936e040e98a2d54ef554a0340b766f37c65ece67ddf81"
A_REV="calculator-v2026.12.27-693-gd84689bd52a4"
A_REV_HASH="ca42ea63719d166a1d6e05a95a54089a62036e8883d9c16d497ca9cc2dc53d18"
A_ARTIFACTS={
 "libnoctalia_auth_ui.a":{"bytes":87730,"sha256":"aef99993c21374db147c25c37a7fca965d7131fa1b4ef350bff356d8af85a81c"},
 "subprojects/libdesk-system/libdesk_system.a":{"bytes":5151008,"sha256":"81bbbd1a5a6ef9614ac8f8e56a4007c7800fddb590e37fd81fa6f0e6e4ba4872"},
 "subprojects/libdesk-ui/libdesk_ui.a":{"bytes":3224698,"sha256":"4fb8145110cea43ca6b0d9b2746415d8858b05a1e54b286f46f9d9eb551aacbd"},
}
A_COUNTS={"compile":323,"exact-archive-compound":2,"exact-archive-rsp-expanded":1,
          "exact-layer-shell-sed":1,"meson-vcstagger":1,"python-header":3,"wayland-scanner":57}
# Run211 raw control/input/tool values: paths are exact own scratch-relative or
# the previously reviewed installed system protocol/tool files. No scan elsewhere.
CONTROL={
  "meta/aliases.json": "7035f34d1e5d0fdfa21251b954910c5f1aa4579c2a5f0e3fa48ac1efc6f8dce2",
  "meta/intro-buildoptions.json": "37eef96814cb10a408d3aff8d1b4758c9b40efdfdc76f0de1a15ad43557fec11",
  "meta/intro-compilers.json": "5d6fcf0c64f35075aa3457c03dd117886cd8bfaee49a03570625b44ab0ccdb36",
  "meta/intro-dependencies.json": "bc8bd7952d77709658985dbd14db1d1956e860b36219cb8bcbc151943a7dc2dc",
  "meta/intro-targets.json": "ce24fadfc50314b657938502c8b54069b26cf6e6fdc14f4958ad434ce0f87b21",
  "meta/intro-tests.json": "2713675961bf3f50feb5c4571c3690700a7d11d8bd2d0b692e4442b1c55213bd",
  "meta/receipt.json": "34aebd43ccf2418ea4c5656a261282f167a33bc67e2722030ad8f4da56635e40",
  "meta/selected-compile-rows.json": "ce13f302a77988fef46babc476607760d1dd8f6ee03c0256dcaef5324b39e2b1",
  "meta/target-plan.json": "83730b33a4a52629f710dfb3246615f0dd9af3e6d7ad9e1643c7b6916d331e23",
  "meta/tool-versions.json": "3c2bbcd8d60a4123317b300533c14f5b34e89562705cdeda86e9a7ac698ac7c0",
  "src/shell/build-score/build.ninja": "050be19ff3679d90b0ee527f38b5d5f35a10ad6814a2eccf041d0e6bef833a4d",
  "src/shell/build-score/compile_commands.json": "9e3a418d7bb32143da6b6f2d3de5cf179044568a18b71add81390aa1cdc02ffa",
  "src/shell/build-score/lazy-sonames.txt": "ea3dadaba45b14e09f12bae995176a78eb1e4b6d602afbc03f4eb451fbdcbde0"
}
INPUTS={
  "src/libdesk-ui/data/symbols.toml": "cf3be92ace816c96ff401918dede6ea5ad5a2d668ca72d88d7cbd945c1cd22d9",
  "src/libdesk-ui/data/tabler.json": "bf301c2f5282962a7bf6ed9590f3895807d1aae7153e904fc0e62e395061086e",
  "src/libdesk-ui/protocols/cursor-shape-v1.xml": "070c9a43c024a8059db77f556121f4477c63d83af6d78e422d7b25523cba5966",
  "src/libdesk-ui/protocols/gen-symbols.py": "9d80c4365e66169729fd7de641f312b1799b028fc5b8d5a94f759775fbde7207",
  "src/libdesk-ui/protocols/gen-tabler-glyphs.py": "13d9d71110b3646c5b177dfd2180312f2f22e09084a694bdee4d9294d230fdd1",
  "src/libdesk-ui/protocols/text-input-unstable-v3.xml": "160815cda13c285a30df1971d8f0a5b3aac07071537df59916d2f748b18e4f59",
  "src/protocol/andromeda-toplevel-thumbnail-v1.xml": "5dbc4a99b5b12f5d3958eed68ed422ea8f340708f61c70621966ea61ab1a2efe",
  "src/protocol/design-tokens.toml": "479100303223dce23a719a3999544be6627c6ab66c840b8ea845883c6150d250",
  "src/protocol/desktop-unstable-v1.xml": "3316c63e749a6d63a7587172beb90bf9cb56eb5356cbaa5cdb9061c32b00c114",
  "src/protocol/dsk-app-menu-v1.xml": "dd611777fc2b5b2f620f87c4f7c00b02177c469dff153a46bf19a945e3774966",
  "src/protocol/dsk-surface-v1.xml": "1d1a3c3ad8c34c9da7a83040fadec2c959bb45bb9d4fb46a67b21e5516eddc5e",
  "src/protocol/gen-design-tokens.py": "14aa1203929c10c26cedced412de1be16fc8d904e56b289ab0546af2354a4f31",
  "src/protocol/hyprland-focus-grab-v1.xml": "0bc60c14d27f9079e0d1d9d706f91e67ad7da585f3b7f34ff7186a376c0285b4",
  "src/protocol/theme-vocabulary.toml": "b3c19d20a518febcdff128aed926daace7e291086a6e557ec52b15e3de3201b2",
  "src/protocol/virtual-keyboard-unstable-v1.xml": "7ad7870003ecd592cae47dc19d277a609b7f18fd7b7be012623cf3225a7294f5",
  "src/protocol/wlr-data-control-unstable-v1.xml": "5ac39552975b28d0ea42f636a79b7fc8e2d1fcfa31cbe173f549bd4b044ae2de",
  "src/protocol/wlr-foreign-toplevel-management-unstable-v1.xml": "7caff6142224f6658ba14f2d4c57a90ef46b51661b34020bf617add09fe61090",
  "src/protocol/wlr-layer-shell-unstable-v1.xml": "87e0b9c837aecd6977f76f3c47d73088b7159871f5d979dc1840f6cadb5e2ed8",
  "src/protocol/wlr-output-management-unstable-v1.xml": "65b0f82a6cf129bf1a1c31a2428795abd33886c15ddd5f3ad97e5922d7bdc3a7",
  "src/protocol/wlr-output-power-management-unstable-v1.xml": "7ebd98f3449d246a57829e4b4dd9fbc3ef98e3dd42fa94ea102f14f490eb20de",
  "src/shell/protocols/wlr-gamma-control-unstable-v1.xml": "4065cbc291a80348b7ef311168fbfb5cf245efe977a6dc32211291ef1a9529a1",
  "src/shell/protocols/wlr-screencopy-unstable-v1.xml": "0f50f6187965b02782a12ba346ad950d6031454f6af6e1ac5b341a279ef16d56",
  "src/shell/src/core/git_revision.h.in": "9e2b519aa42c7e8413f63b2d72658c94865bd28384b032054707ad44f05d171a",
  "/usr/share/wayland-protocols/stable/presentation-time/presentation-time.xml": "0a9e4ee351aada90af9d165a540b86ad9d85f740ce87cf8c26490dd1ae701b5f",
  "/usr/share/wayland-protocols/stable/viewporter/viewporter.xml": "dcb12279a03746301fe490aaed4b38a403485a925abfce2ccfceb644e104fe71",
  "/usr/share/wayland-protocols/stable/xdg-shell/xdg-shell.xml": "8cd3980d0783e1f55d12901ac51533204af71487cc4dc69ee00bb7096647d9de",
  "/usr/share/wayland-protocols/staging/ext-background-effect/ext-background-effect-v1.xml": "e463b7863c97d7be05489b52b15cd0b3a5d8290b51340f62023b47d03b4217e3",
  "/usr/share/wayland-protocols/staging/ext-data-control/ext-data-control-v1.xml": "293deba5dfdb974fbcf8dcf891a30a51a36a8bba0047dc6bdf6a03194089b7fb",
  "/usr/share/wayland-protocols/staging/ext-foreign-toplevel-list/ext-foreign-toplevel-list-v1.xml": "6b2ffb3a07d679d1c4170263adfefb9a7c37dd34ed3db5180bf58cb8ff8fbd0b",
  "/usr/share/wayland-protocols/staging/ext-idle-notify/ext-idle-notify-v1.xml": "e56a9c22684e6b46655f7221b798328e304c1efc8f63f01241a1cf8c070f4c30",
  "/usr/share/wayland-protocols/staging/ext-image-capture-source/ext-image-capture-source-v1.xml": "4ef41d15e4cdb9f550158391358ceec724a6708b43b7efedec03121a6bb8458d",
  "/usr/share/wayland-protocols/staging/ext-image-copy-capture/ext-image-copy-capture-v1.xml": "41a446653f788fabb404cab3168c0bd667c1ff4b54f1f0bb1e18810a1f47d73f",
  "/usr/share/wayland-protocols/staging/ext-session-lock/ext-session-lock-v1.xml": "a05df7d95c5e523e457037b3a149484e8064828cda66971f3c7caeb87d597a81",
  "/usr/share/wayland-protocols/staging/ext-workspace/ext-workspace-v1.xml": "9b449d9d5d40f6032eba9813d18093b84f249a2cf38d6755dec7bca7eb96b0f3",
  "/usr/share/wayland-protocols/staging/fractional-scale/fractional-scale-v1.xml": "42945a10487cebe2f16c2f0284f263957d78325748409bfa8bcada385b65f86a",
  "/usr/share/wayland-protocols/staging/xdg-activation/xdg-activation-v1.xml": "d8418be2d5738d50aff788bef1c7574f33f26659aa045447ff2ef9b78c58fe01",
  "/usr/share/wayland-protocols/staging/xdg-system-bell/xdg-system-bell-v1.xml": "863c5efcb1a19961c019d23b9875ab84a158da802f5622f5ecc30522c6019330",
  "/usr/share/wayland-protocols/unstable/idle-inhibit/idle-inhibit-unstable-v1.xml": "c2ac9f002c6669ca6c02eb9b587b8e9108e3ce6deab4a2de58b576f4f864ca38",
  "/usr/share/wayland-protocols/unstable/keyboard-shortcuts-inhibit/keyboard-shortcuts-inhibit-unstable-v1.xml": "9430553bcd72c2ba98e7650efefa8653f863380f1bdddcf30c1e4950389974af",
  "/usr/share/wayland-protocols/unstable/pointer-gestures/pointer-gestures-unstable-v1.xml": "9f7b6ad542f444001312113395b8de6f24e59d6f0c57c9b44f6c3c498ef004d7",
  "/usr/share/wayland-protocols/unstable/primary-selection/primary-selection-unstable-v1.xml": "d568482ba84df6e531698b1f531810860995ca24d69495427fe43aee6017f52c",
  "/usr/share/wayland-protocols/unstable/xdg-decoration/xdg-decoration-unstable-v1.xml": "68753c4a85a28659e3aa1fe0f138329a8bf3dff0b4789f4663a2c7fedbfecf2f",
  "/usr/share/wayland-protocols/unstable/xdg-foreign/xdg-foreign-unstable-v2.xml": "625d83fbb068f48e69e739eafde507f10cdfe7480146f3ac10af9a2ddf551c80",
  "/usr/share/wayland-protocols/unstable/xdg-output/xdg-output-unstable-v1.xml": "363d547c3eefe8959160cac903ff90b311d4b183005557d73640d9df2cfd7f79"
}
TOOLS={
  "/usr/bin/bash": "c14c8f498f3be96f076ceb07d65dba584a86dca3c86b5dce65ed0f6cae73358d",
  "/usr/bin/c++": "f04191f6a7b2cd7d9a62e1745872b8a6088791e5af6955488c69c9b2c4668bc9",
  "/usr/bin/ccache": "92247b58bdeb29b7226ca0370bfa838d3d9a5bf995edccf20362d58a4a0c549c",
  "/usr/bin/gcc": "8aac907d6fbf40394b424b5fa4a2ad1aa291dac7d3a0315c5b415c1f5ace1287",
  "/usr/bin/gcc-ar": "9d3b7bf4d2c017e1e553301d41b697ec72a0f24b00a5fe4e84029121529585b9",
  "/usr/bin/git": "ed59f7b7f863beac0cb1acad817cf8fb1c39d9a8aa7f8fc4aec4926f730549b6",
  "/usr/bin/meson": "0eff7cc91fa7e850587d4b2add9c9c1e3a1e249fdac229078d99ae399ffb104c",
  "/usr/bin/python3.14": "2f02aa4f93265e0ad19d8ffaaef9703d515921c14474a451b8e2d83c583ca233",
  "/usr/bin/rm": "a5b7ff8da17e0b79e161d8fc912c92ad1b38dc6181e2b5d7c787f9590a78da65",
  "/usr/bin/sed": "c16be69e87ba0f9c5f364e3d25060d872629e26ba9db8681ad962f4485f6f31a",
  "/usr/bin/wayland-scanner": "ce267015aacab2108ac8a76f273ef5431161603e1b63c7d976847b3f467bef51"
}

def must(v,why):
    if not v: raise RuntimeError(why)

def digest(p):
    h=hashlib.sha256()
    with p.open("rb") as f:
        for block in iter(lambda:f.read(1<<20),b""):h.update(block)
    return h.hexdigest()

def hash_bytes(x):return hashlib.sha256(x).hexdigest()

def canonical(x):return json.dumps(x,ensure_ascii=True,sort_keys=True,separators=(",",":")).encode("ascii")

def argv(line):return tuple(shlex.split(line,posix=True))

def read_json(p):
    with p.open() as f:return json.load(f)

def load_graph():
    p=Path(__file__).resolve(strict=True).with_name("stage_a_graph_review.py")
    must(p.is_file() and not p.is_symlink() and digest(p)==GRAPH_SHA,"wrong exact V4 graph helper")
    spec=importlib.util.spec_from_file_location("stage_a_v4_definitions",p)
    must(spec is not None and spec.loader is not None,"helper import unavailable")
    mod=importlib.util.module_from_spec(spec);spec.loader.exec_module(mod)
    return mod

def scope(g,m):
    root=Path(m.one_line(m.git(Path.cwd().resolve(strict=True),"rev-parse","--show-toplevel"))).resolve(strict=True)
    own=Path(__file__).resolve(strict=True)
    must(own==root/(REL+NAME),"unexpected metadata helper path")
    head=m.one_line(m.git(root,"rev-parse","HEAD"))
    must(m.one_line(m.git(root,"rev-list","--parents","-n","1",head)).split()==[head,PARENT],"metadata HEAD not exact V4 child")
    must(m.one_line(m.git(root,"rev-parse",PARENT+"^{tree}"))==PARENT_TREE,"V4 parent tree mismatch")
    diff=m.git(root,"diff-tree","--no-commit-id","--name-status","-r","-z",PARENT,head)
    must(diff==b"A\0"+(REL+NAME).encode()+b"\0","metadata child changed more than own added script")
    must(not m.git(root,"status","--porcelain","--untracked-files=no"),"metadata checkout dirty")
    must(m.one_line(m.git(root,"hash-object","--no-filters",own))==m.one_line(m.git(root,"rev-parse","HEAD:"+REL+NAME)),
         "metadata helper bytes changed")
    for filename,sha,blob in (("stage_a_graph_review.py",GRAPH_SHA,GRAPH_BLOB),("stage_a_build.py",BUILD_SHA,BUILD_BLOB)):
        p=root/(REL+filename)
        must(p.resolve(strict=True)==p and p.is_file() and digest(p)==sha,"V4 helper file changed")
        must(m.one_line(m.git(root,"rev-parse","HEAD:"+REL+filename))==blob,"V4 helper blob changed")
    return head

def owned_file(p,b):
    must(p.resolve(strict=True)==p and p.is_file() and not p.is_symlink() and p.is_relative_to(b),
         "expected regular own build output absent/escaped")
    st=p.stat()
    must(st.st_uid==os.getuid() and not st.st_mode&0o022,"wrong build output owner or mode")
    return {"bytes":st.st_size,"sha256":digest(p)}

def local_system_tool(name,expected=None):
    p=Path("/usr/bin")/name;q=p.resolve(strict=True);st=q.stat()
    must(q.is_relative_to(Path("/usr/bin")) and stat.S_ISREG(st.st_mode) and st.st_uid==0 and
         not st.st_mode&0o022 and os.access(q,os.X_OK),"unexpected local tool "+name)
    h=digest(q)
    if expected:must(h==expected,"local tool bytes changed "+name)
    return p,q,h

def run_ar_table(archive,env):
    # Metadata listing only. GNU ar t does not modify archives or invoke target code.
    p,q,h=local_system_tool("ar")
    r=subprocess.run([str(p),"t",str(archive)],env=env,stdout=subprocess.PIPE,stderr=subprocess.PIPE,
                     timeout=30,check=False)
    must(r.returncode==0 and not r.stderr,"archive table metadata call failed")
    return r.stdout.decode("utf-8").splitlines(),{"path":str(q),"sha256":h}

def commands(data):
    # Exact Ninja -t commands output: remove only a known informational banner.
    return [l for l in data.decode("utf-8").splitlines() if l.strip() and not l.startswith("ninja: Entering directory ")]

def dry_commands(data):
    out=[]
    for line in data.decode("utf-8").splitlines():
        if not line.strip() or line.startswith("ninja: Entering directory "):continue
        m=re.fullmatch(r"\[\s*\d+/\d+\]\s+(.*)",line)
        must(m is not None,"unknown dry-run metadata line: "+line[:180])
        out.append(m.group(1))
    return out

def buildpath(b,x):
    p=Path(x)
    return (p if p.is_absolute() else b/p).resolve(strict=False)

def compile_map(b):
    rows={}
    for x in read_json(b/"compile_commands.json"):
        a=tuple(x["arguments"]) if "arguments" in x else argv(x["command"])
        must(a not in rows,"duplicate exact compilation database command")
        rows[a]=x
    return rows

def output_of_compile(b,a):
    must(a.count("-o")==1 and a.count("-c")==1,"not a single known compile command")
    p=buildpath(b,a[a.index("-o")+1])
    must(p.is_relative_to(b) and p.suffix==".o","compile output not own object")
    return p

def read_stage_a(g,m,root,src,b,meta,env):
    # The first review proved these exact graph bytes, the build receipt proved
    # three archives but thin members require actual byte pinning now.
    receipt=read_json(meta/"stage-a-build-receipt.json")
    must(receipt["status"]=="STAGE_A_BUILD_ONLY_OK" and receipt["candidate"]==g.CAND and
         receipt["helper_head"]==PARENT and receipt["review_sha256"]==A_REVIEW and
         receipt["execution_env_sha256"]==A_ENV and receipt["ccache_disabled"] and receipt["baseline_unchanged"]
         and receipt["exit"]==0 and receipt["artifacts"]==A_ARTIFACTS and receipt["revision"]==A_REV and
         receipt["revision_header_sha256"]==A_REV_HASH and receipt["build_log_sha256"]==A_LOG,
         "run212 exact Stage A receipt mismatch")
    must(digest(meta/"stage-a-build.log")==A_LOG,"Stage A build log changed")
    a_data=(meta/"A-commands.txt").read_bytes()
    must(hash_bytes(a_data)==g.A_COMMANDS_SHA256 and digest(meta/"A-dry.txt")==g.A_DRY_SHA256,"Stage A original graphs changed")
    a_lines=commands(a_data);must(len(a_lines)==388,"Stage A original command count differs")
    cm=compile_map(b);objs=set();gen=set();members={};counts=collections.Counter();vcs=None
    for line in a_lines:
        a=argv(line);must(bool(a),"empty Stage A command")
        if a in cm:
            p=output_of_compile(b,a)
            must(p not in objs,"duplicate Stage A object output")
            objs.add(p);counts["compile"]+=1
        elif Path(a[0]).name=="rm":
            # Exact archive command previously verified in Stage A, again
            # validate expected output and response-file expansion from graph.
            must(len(a)>=8 and a[1]=="-f" and a[3]=="&&" and a[2]==a[6],"unexpected archive shape")
            target=a[2];must(target in A_ARTIFACTS and target not in members,"unexpected archive target")
            if a[7:]==(g.RSP_TOKEN,):
                must(target==g.RSP_ARCHIVE and hash_bytes(line.encode())==g.RSP_RAW_SHA256,"unexpected archive response")
                rsp=g.run_metadata(m,b,["-t","compdb","-x",g.RSP_RULE],[])
                chosen=[x for x in json.loads(rsp) if x.get("output") and buildpath(b,x["output"])==b/target]
                must(len(chosen)==1,"missing exact response expansion")
                exp=chosen[0]["command"];must(hash_bytes(exp.encode())==g.RSP_EXPANDED_SHA256,"response expansion changed")
                e=argv(exp);must(e[:7]==a[:7] and all(not v.startswith("@") for v in e[7:]),"unexpected expansion")
                tokens=e[7:];counts["exact-archive-rsp-expanded"]+=1
            else:
                must(not any(v.startswith("@") for v in a[7:]),"unknown response argument")
                tokens=a[7:];counts["exact-archive-compound"]+=1
            paths=[buildpath(b,v) for v in tokens]
            must(len(paths)==g.EXPECTED_MEMBER_COUNTS[target] and all(x.is_relative_to(b) and x.suffix==".o" for x in paths),"wrong archive members")
            members[target]=paths
        elif Path(a[0]).name=="wayland-scanner":
            must(len(a)==4 and a[1] in ("client-header","private-code","public-code"),"unknown scanner shape")
            p=buildpath(b,a[3]);gen.add(p);counts["wayland-scanner"]+=1
        elif Path(a[0]).name in ("sh","bash","dash"):
            must(len(a)==7 and a[1]=="-c" and a[2]==g.SHELL_LAYER_BODY and a[3]=="_","unknown shell generator")
            gen.add(buildpath(b,a[6]));counts["exact-layer-shell-sed"]+=1
        elif re.fullmatch(r"python3(?:\.[0-9]+)?",Path(a[0]).name):
            must(Path(a[1]).name in g.GENERATORS,"unknown Python generator")
            gen.add(buildpath(b,a[-1]));counts["python-header"]+=1
        elif Path(a[0]).name=="meson":
            must(len(a)==15 and a[1:3]==("--internal","vcstagger") and a[10:]==("describe","--tags","--always","--dirty=-dirty","--abbrev=12"),"unknown Meson generator")
            gen.add(buildpath(b,a[4]));counts["meson-vcstagger"]+=1;vcs=line
        else:raise RuntimeError("unexpected previously reviewed Stage A command")
    must(dict(counts)==A_COUNTS,"Stage A original classified counts changed")
    flat=[p for vs in members.values() for p in vs]
    must(len(flat)==323 and len(set(flat))==323 and set(flat)==objs,"Stage A complete archive/object union changed")
    must(len(gen)==62 and all(p.is_relative_to(b) and p.suffix in (".h",".c") for p in gen),"wrong original generated output set")
    gen_manifest={p.relative_to(b).as_posix():owned_file(p,b) for p in sorted(gen)}
    must(gen_manifest["noctalia_git_revision.h"]["sha256"]==A_REV_HASH,"Stage A revision header changed")
    artifacts={};member_manifests={};ar_identity=None
    for name,expected in A_ARTIFACTS.items():
        p=b/name;data=owned_file(p,b);must(data==expected,"Stage A archive bytes changed "+name)
        with p.open("rb") as f:magic=f.read(8)
        must(magic==b"!<thin>\n","expected GNU thin archive "+name)
        table,ident=run_ar_table(p,env)
        if ar_identity is None:ar_identity=ident
        must(ident==ar_identity,"archive metadata tool changed")
        expected_members=members[name]
        # ar t may print an absolute resolved member, b-relative path,
        # or archive-parent-relative stored name. Require one unique exact
        # graph member and same ordered table; never read unknown paths.
        table_paths=[]
        for raw in table:
            q=Path(raw);options={q.resolve(strict=False)} if q.is_absolute() else {(b/q).resolve(strict=False),(p.parent/q).resolve(strict=False)}
            matches=options & set(expected_members)
            must(len(matches)==1,"unexpected thin archive member name")
            table_paths.append(next(iter(matches)))
        must(table_paths==expected_members,"actual thin archive member table differs from approved graph")
        manifest={x.relative_to(b).as_posix():owned_file(x,b) for x in expected_members}
        member_manifests[name]=manifest
        artifacts[name]={"archive":data,"thin":True,"member_count":len(manifest),
                         "member_bytes":sum(x["bytes"] for x in manifest.values()),
                         "members_sha256":hash_bytes(canonical(manifest))}
    all_manifest={k:v for d in member_manifests.values() for k,v in d.items()}
    must(len(all_manifest)==323,"duplicate actual member manifest")
    score=[(p,x) for p,x in all_manifest.items() if p.endswith("src_util_fuzzy_match.cpp.o")]
    must(len(score)==1,"candidate scoring object not uniquely pinned")
    info={"archive_receipt":artifacts,"all_member_count":323,"all_member_sha256":hash_bytes(canonical(all_manifest)),
          "generated_count":62,"generated_sha256":hash_bytes(canonical(gen_manifest)),
          "generated_revision":gen_manifest["noctalia_git_revision.h"],
          "scoring_object":{"path":score[0][0],**score[0][1]},"ar_table_tool":ar_identity,
          "original_graph_sha256":hash_bytes(a_data)}
    return info,all_manifest,gen_manifest,set(a_lines),vcs,cm

def describe_graph(g,m,root,src,b,meta,a_lines,vcs,cm):
    plan=read_json(meta/"target-plan.json")
    group=plan["groups"]["B"]["targets"]
    must(group==[plan["targets"]["noctalia_core"]] and group==["libnoctalia_core.a"],"unexpected B target")
    for k in ("noctalia_core","noctalia_cold","app_provider_typo_test","search_broker_test","search_ranker_test"):
        q=buildpath(b,plan["targets"][k]);must(q.is_relative_to(b) and not q.exists(),"future target already present")
    full=(meta/"B-commands.txt").read_bytes()
    live=g.run_metadata(m,b,["-t","commands"],group)
    must(full==live,"Stage B original graph differs from current locked Ninja graph")
    b_lines=commands(full)
    must(len(b_lines)==614,"Stage0 B command count differs")
    prior_dry=dry_commands((meta/"B-dry.txt").read_bytes())
    now_data=g.run_metadata(m,b,["-n","-v"],group)
    now=dry_commands(now_data)
    must(bool(now),"unexpected empty Stage B dry-run")
    counts=collections.Counter(now);full_counts=collections.Counter(b_lines)
    must(not counts-full_counts,"active Stage B dry graph contains command outside exact original full B graph")
    must(not counts-collections.Counter(prior_dry),"post-A active dry graph not subset of exact Stage0 B dry graph")
    repeat=set(now)&a_lines
    must(repeat<=({vcs} if vcs else set()),"Stage B would rebuild an already-pinned Stage A command")
    # Metadata-only classify; root reviews actual new noncompiler shapes before
    # any later build. No broad allowlist; nothing here approves execution.
    compile_groups=collections.Counter();source_roots=collections.Counter();gen_inputs=[]
    unknown=[];compound=[];known_compiles=0;new_objects=set()
    for line in now:
        a=argv(line)
        if a in cm:
            p=output_of_compile(b,a)
            file=buildpath(b,a[a.index("-c")+1]);must(p not in new_objects,"duplicate active compile output")
            row=cm[a];must(Path(row["directory"]).resolve(strict=True)==b and buildpath(b,row["file"])==file,
                          "active compiler directory/source differs from pinned compilation database")
            must(not p.exists() and (file.is_relative_to(src) or file.is_relative_to(b)),"active compile input/output outside expected scope or already built")
            must(a[0]=="/usr/bin/ccache" and a[1] in ("cc","c++"),"unexpected local compiler wrapper")
            new_objects.add(p);known_compiles+=1
            rel=p.relative_to(b);compile_groups[rel.parts[0] if rel.parts[0]!="subprojects" else "/".join(rel.parts[:2])]+=1
            if file.is_relative_to(b):
                gen_inputs.append(str(file.relative_to(b)))
            else:
                source_roots[file.relative_to(src).parts[0]]+=1
        elif line==vcs:
            compound.append({"kind":"previously-reviewed-vcs-tag-metadata","argv":list(a),"sha256":hash_bytes(line.encode())})
        else:
            label=Path(a[0]).name if a else "empty"
            entry={"first":label,"tokens":len(a),"line_sha256":hash_bytes(line.encode()),"argv_first":list(a[:10]),"argv_last":list(a[-3:])}
            if len(line)<=2500:entry["command"]=line
            # All new noncompiler commands need independent classification.
            unknown.append(entry)
    overlap=collections.Counter(b_lines)&collections.Counter(a_lines)
    c=(meta/"C-commands.txt").read_bytes()
    other=[]
    for name in ("D1","D2","D3"):
        p=meta/(name+"-commands.txt")
        other.append({"group":name,"stored_command_lines":len(commands(p.read_bytes())),"stored_sha256":digest(p)})
    return {"target":group,"full_stage0_and_current_sha256":hash_bytes(full),"full_command_count":len(b_lines),
            "overlap_A_full_count":sum(overlap.values()),"full_not_in_A":len(b_lines)-sum(overlap.values()),
            "stage0_B_dry_count":len(prior_dry),"stage0_B_dry_sha256":digest(meta/"B-dry.txt"),
            "after_A_dry_count":len(now),"after_A_dry_sha256":hash_bytes(now_data),
            "after_A_line_order_sha256":hash_bytes(canonical(now)),
            "active_compile_db_matches":known_compiles,"active_object_groups":dict(compile_groups),
            "active_source_roots":dict(source_roots),"generated_compile_input_paths":sorted(set(gen_inputs)),
            "active_A_repeat_count":len(repeat),"active_already_reviewed_metadata":compound,
            "new_noncompiler_commands_need_review":unknown[:50],"new_noncompiler_count":len(unknown),
            "new_noncompiler_summary_sha256":hash_bytes(canonical(unknown)),
            "stored_C_count":len(commands(c)),"stored_C_sha256":hash_bytes(c),"stored_D":other,
            "execution_approval":False}

def main():
    p=argparse.ArgumentParser(description=__doc__);p.add_argument("--scratch-root",required=True)
    a=p.parse_args()
    must(sys.flags.isolated and sys.dont_write_bytecode and os.getuid()!=0,"requires nonroot Python -I -B")
    g=load_graph();env=g.enforce_clean_environment();m=g.load_stage0()
    must(hash_bytes(canonical(env))==A_ENV,"current clean environment differs from reviewed Stage A")
    for name in ("git","ninja","meson","timeout"):
        local_system_tool(name)
    head=scope(g,m);root,src,b,meta=g.private_paths(a.scratch_root)
    baseline=m.baseline_state()
    stage0=read_json(meta/"receipt.json");must(baseline==stage0["baseline_hashes"],"baseline changed")
    m.source_state(src)
    for tree in (src,m.BASE_SOURCE):
        must(not m.git(tree,"status","--porcelain","--untracked-files=no","--","protocol","motion"),"shared source dirty")
    must(canonical(m.aliases(src))==canonical(read_json(meta/"aliases.json")),"verified source aliases changed")
    for rel,h in CONTROL.items():
        p=root/rel;must(p.is_relative_to(root) and p.resolve(strict=True)==p and digest(p)==h,"run211 control changed")
    for rel,h in INPUTS.items():
        p=Path(rel) if rel.startswith("/") else root/rel
        must(p.resolve(strict=True)==p and digest(p)==h,"run211 generator input changed")
    for name,h in TOOLS.items():
        p=Path(name);st=p.stat();must(p.resolve(strict=True)==p and p.is_relative_to(Path("/usr/bin")) and
                                     stat.S_ISREG(st.st_mode) and st.st_uid==0 and not st.st_mode&0o022 and digest(p)==h,
                                     "run211 tool changed "+p.name)
    must(g.check_jemalloc()["sha256"]=="a3ba8139eebaa5bec5ff2185d2688a8552e8014a397ef130af523be09b239909","named dependency changed")
    ainfo,members,generated,a_lines,vcs,cm=read_stage_a(g,m,root,src,b,meta,env)
    bmeta=describe_graph(g,m,root,src,b,meta,a_lines,vcs,cm)
    # No build commands ran; still verify byte identity of A members/output
    # before reporting this read-only snapshot.
    must(all(owned_file(b/k,b)==v for k,v in members.items()),"Stage A member bytes changed during metadata review")
    must(all(owned_file(b/k,b)==v for k,v in generated.items()),"Stage A generated bytes changed during metadata review")
    must(all(owned_file(b/k,b)==v for k,v in A_ARTIFACTS.items()),"Stage A archive changed")
    must(m.baseline_state()==baseline,"baseline changed during metadata review")
    for rel,h in CONTROL.items():must(digest(root/rel)==h,"run211 control changed during metadata review")
    m.source_state(src)
    for tree in (src,m.BASE_SOURCE):
        must(not m.git(tree,"status","--porcelain","--untracked-files=no","--","protocol","motion"),"shared source changed")
    report={"status":"STAGE_B_METADATA_ONLY_NOT_APPROVED","helper_head":head,"stage_a_head":PARENT,"candidate":g.CAND,
            "scratch":str(root),"stage_a_review_sha256":A_REVIEW,"stage_a":ainfo,"stage_b":bmeta,
            "execution_env_sha256":hash_bytes(canonical(env)),"controls_unchanged":True,"baseline_unchanged":True}
    print("STAGE_B_METADATA_SHA256",hash_bytes(canonical(report)),flush=True)
    print(json.dumps(report,sort_keys=True,ensure_ascii=True),flush=True)

if __name__=="__main__":
    try: main()
    except Exception as e:
        print("HOLD_STAGE_B_METADATA",type(e).__name__,str(e)[:900],flush=True)
        raise SystemExit(1)
