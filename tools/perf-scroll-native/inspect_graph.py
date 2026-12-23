#!/usr/bin/env python3
"""Read-only review of exact Stage1 run191; no command execution except Git/Ninja metadata."""
import argparse, collections, hashlib, importlib.util, json, os, re, shlex, shutil, stat, sys
from pathlib import Path

STAGE1_HEAD = "4ff488f97e2e3cdfbdd6782c3368232696fc2861"
PREVIOUS_INSPECT_HEAD = "da04113f94ba30cbb716016b434e91b0752d4169"
RSP_LINE = 517
RSP_TARGET = "subprojects/wlroots/libwlroots-0.20.so"
RSP_FILE = RSP_TARGET + ".rsp"
RSP_RULE = "c_LINKER_RSP"
RSP_RAW_COMMAND = "cc @subprojects/wlroots/libwlroots-0.20.so.rsp"
RSP_EXPANDED_SHA = "11db3c79339e32dec1d439363efa293ff6d74370afdf0b5b96354c31342eb033"
RSP_OBJECTS_SHA = "b8549c5519007ddcb5d3c0cd8a71442af2ebdcfeccd4c0d0577b7010c2917aea"
RSP_LIBS = (
    "libwayland-server.so","libdrm.so","libxkbcommon.so","libpixman-1.so",
    "libEGL.so","libgbm.so","libGLESv2.so","liblcms2.so","libudev.so","libseat.so",
    "libdisplay-info.so","libinput.so","libxcb.so","libxcb-dri3.so","libxcb-present.so",
    "libxcb-render.so","libxcb-render-util.so","libxcb-shm.so","libxcb-xfixes.so",
    "libxcb-xinput.so","libwayland-client.so","libxcb-composite.so","libxcb-ewmh.so",
    "libxcb-icccm.so","libxcb-res.so","libxcb-errors.so")
RSP_RULE_LINES = (
    " command = cc @$out.rsp",
    " rspfile = $out.rsp",
    " rspfile_content = $ARGS -o $out $in $LINK_ARGS",
    " description = Linking target $out")
SECONDARY_TOOLS = {
    "gcc-ar":("gcc-ar","9d3b7bf4d2c017e1e553301d41b697ec72a0f24b00a5fe4e84029121529585b9"),
    "sh":("bash","c14c8f498f3be96f076ceb07d65dba584a86dca3c86b5dce65ed0f6cae73358d"),
    "cat":("cat","d8b2f1d688e836732b3cb85c3ddf7285714c75dfab3c1fdcf5b55f4174d01791"),
    "sed":("sed","c16be69e87ba0f9c5f364e3d25060d872629e26ba9db8681ad962f4485f6f31a"),
    "awk":("gawk","e01e4c065306928be66d2b5693c37f19e55cf288d97554bb43b2f726f4bd7425"),
    "nm":("nm","b16707aadd1c1953f51fa32d462b2d463a54031f7a743d63e8333c6bf3985abd"),
    "readelf":("readelf","a72f12f3dd8c560554a3ba818bcecbda9178db5befbcc64d91bbb6a241fc21bc"),
    "od":("od","9f2562026883a1dc26a163874dacedc9b8ca7d0f8743250b0a6828535e4ef015"),
}
GENERATOR_FILES = {
    "compositor/andromedafx/render/fx_renderer/shaders/embed.sh":(164,"c007958c4c1d33fc4ad6f4a83d28329df29b265066d6a65fb811b71f83c50b5b"),
    "compositor/subprojects/wlroots/render/gles2/shaders/embed.sh":(161,"cfcc682c945a9d4566a511c17633cc89860d6f849ca93388a2e0075843179552"),
    "compositor/subprojects/wlroots/backend/drm/gen_pnpids.sh":(520,"6403976a70fd49e94acb6e2d41db1635b83a0a0f0f9f625585cb594b570474b7"),
    "protocol/gen-design-tokens.py":(27014,"14aa1203929c10c26cedced412de1be16fc8d904e56b289ab0546af2354a4f31"),
}
WRAPLOCK = "compositor/subprojects/.wraplock"
WRAPLOCK_SHA = "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"
STAGE1_SHA = "4b2cb8cf1d1e3c17524ea452eb9b2459b7cd87596d5c8a9525d4e722090aed66"
INSPECT = "tools/perf-scroll-native/inspect_graph.py"
BUILD = "tools/perf-scroll-native/stage2_build.py"
AUDIT_NAME = "scroll-e4f231c8-qeovy6rp"
BASE_GRAPH_SHA = {
 "compositor/build-baseline-patched/build.ninja":"233adff336abaf032b45c12626e041b265457d3fd804190dd877864d192062bd",
 "compositor/build-baseline-patched/meson-private/coredata.dat":"884f2bd5e471b5d76e07ea4a06cc58ffdc6606cf59bfab84e8bc5e9132fde29b",
 "shell/build-audit/build.ninja":"eea9c5a692065363a6d75e3dbca9483eacc5bc3c1823033efdf4108e3b603078",
 "shell/build-audit/meson-private/coredata.dat":"72c81076bdac0a20524af0809225dfb167e852ed18baf5a304079032fd64f41c"}
FILES = {
 "vendor-source-manifest.json":(74261,"9136e21a1c5085f3b34bb516bede4aad5091c2aae9840e8d54f60ab011e095ef"),
 "meson-setup.log":(12656,"8ede66f58b5a12cd822e216004b19ab1ec4cbff829b2e98cd8d7728342403274"),
 "meson-targets.json":(1120132,"71ba74f4f34250a0368c161b99e863583b19742d1e5b911729ac387150d4f3cf"),
 "meson-options.json":(26641,"08c0b7347a76cd3ebe6172c2dbfbae25c9a2c88c9995d38a7bc9dc3ffb6321e0"),
 "meson-dependencies.json":(11820,"d56bd4b19c9bd7bf9a5a0d9a53adafa76e6296f74f473b0a1c0d8a5b3494b1eb"),
 "ninja-target-query.txt":(1311,"271594594689ddcec5e0712552e38764792aa14eea009a9ccda8c53d82b4fb65"),
 "ninja-full-commands.txt":(438376,"5f0240b089f72aa010934cdfc8b7935aad4c5fa03fd0f9db880963f31b857631"),
 "ninja-dry-plan.txt":(443591,"029c08b4f06859a6a0945fb3425e4ed95ee8f3859b91bbee317bfe61920948d6")}
GRAPH_SHA = {
 "build.ninja":"55e860e2a7d6465c0f76741555055210798a0cebebd5c6f14fb4e69d26a9e28a",
 "meson-private/coredata.dat":"db0ddd2ac85de9dd2964960827e1f65b7301faeccab29fafde16d6959327cdcc"}
EXPECTED = {"compiler_compile":365,"compiler_link_or_probe":3,"meson_internal_review":26,
            "protocol_scanner":121,"python_generator_review":2,"review_compound":2}

def req(ok, message):
    if not ok: raise RuntimeError(message)

def loaded_stage1(repo):
    f=repo/"tools/perf-scroll-native/stage1.py"
    req(f.resolve(strict=True)==f and stat.S_ISREG(f.lstat().st_mode),"stage1 not a regular file")
    data=f.read_bytes()
    req(hashlib.sha256(data).hexdigest()==STAGE1_SHA,"stage1 changed")
    module=importlib.util.module_from_spec(importlib.util.spec_from_file_location("pinned_stage1",f))
    # Execute only these reviewed, hashed helper bytes; no module main.
    exec(compile(data,str(f),"exec"),module.__dict__)
    return module

def helper_repo(head):
    repo=Path(__file__).resolve().parents[2]
    req(Path.cwd().resolve()==repo and re.fullmatch("[0-9a-f]{40}",head),"helper repo / exact SHA")
    s=loaded_stage1(repo)
    req(s.gt(repo,"rev-parse","HEAD")==head,"helper HEAD mismatch")
    req(s.gt(repo,"rev-list","--parents","-n","1","HEAD").split()==[head,PREVIOUS_INSPECT_HEAD],"must be one direct child of run201 inspection helper")
    req(set(s.gt(repo,"diff","--name-status",PREVIOUS_INSPECT_HEAD,head).splitlines())==
        {"M\t"+INSPECT,"M\t"+BUILD},"revision modifies only inspection and build scripts")
    req(set(s.gt(repo,"diff","--name-status",STAGE1_HEAD,head).splitlines())==
        {"A\t"+INSPECT,"A\t"+BUILD},"combined helper only adds inspection and build scripts")
    s.git_clean(repo)
    for rel in (INSPECT,BUILD):
        req(s.fingerprint_file(repo/rel,git_blob=True)==s.gt(repo,"rev-parse","HEAD:"+rel),"helper file differs")
    return repo,s

def own_dir(s,p):
    s.strict_dir(p)
    st=p.stat()
    req(st.st_uid==os.geteuid() and stat.S_IMODE(st.st_mode)==0o700,"private directory changed: "+str(p))
    return p

def owned_out(build,arg):
    p=Path(arg)
    p=Path(os.path.abspath(build/p))
    return p.is_relative_to(build) and p!=build and p.resolve(strict=False)==p

def source_class(build,src,audit,item):
    # lexical inventory only; not an assertion about compiler implicit includes or shell semantics.
    if item.startswith("/"):
        p=Path(os.path.normpath(item))
    else:
        p=Path(os.path.abspath(build/item))
    if p.is_relative_to(build): return "owned-build",str(p.relative_to(build))
    if p.is_relative_to(src): return "owned-source",str(p.relative_to(src))
    if p.is_relative_to(audit): return "owned-audit",str(p.relative_to(audit))
    if any(p.is_relative_to(Path(q)) for q in ("/usr/bin","/usr/include","/usr/lib","/usr/lib64","/usr/share","/bin","/lib","/lib64")):
        return "installed-system",str(p)
    return "REVIEW_OTHER",str(p)

def wraplock_receipt(s,src):
    # Meson 1.13.1 Resolver.resolve uses DirectoryLock(".wraplock"), which opens
    # w+, acquires flock, then closes without unlink. Run198 observed exact zero
    # bytes, mode 0644, UID 1000. Check that one expected artifact, never remove it.
    p=src/WRAPLOCK
    req(p.parent.resolve(strict=True)==p.parent and p.resolve(strict=True)==p,
        "wraplock path is not canonical")
    st=p.lstat()
    req(stat.S_ISREG(st.st_mode) and not p.is_symlink() and st.st_uid==os.geteuid() and
        st.st_nlink==1 and st.st_size==0 and stat.S_IMODE(st.st_mode)==0o644,
        "wraplock does not match observed owner, regular, single-link, empty mode0644 file")
    sha=s.fingerprint_file(p)
    end=p.lstat()
    def identity(x):
        return (s.ident(x), x.st_uid, x.st_gid, x.st_nlink)
    req(identity(st)==identity(end) and sha==WRAPLOCK_SHA,"wraplock changed or nonempty")
    return {"path":WRAPLOCK,"sha256":sha,"uid":st.st_uid,"gid":st.st_gid,
            "bytes":st.st_size,"mode":"0644","nlink":st.st_nlink,"device":st.st_dev,
            "inode":st.st_ino,"mtime_ns":st.st_mtime_ns}

def secondary_receipt(s,src,env):
    # Exact secondary tools from runs203/204, including od used by both embedders.
    out={}
    for name,(base,sha) in SECONDARY_TOOLS.items():
        p=(Path("/usr/bin")/name).resolve(strict=True)
        st=p.lstat()
        req(p==Path("/usr/bin")/base and stat.S_ISREG(st.st_mode) and
            st.st_uid==0 and not st.st_mode&0o022,"secondary installed tool location/ownership differs: "+name)
        actual=s.fingerprint_file(p)
        req(actual==sha,"secondary tool fingerprint changed: "+name)
        req(Path(shutil.which(name,path=env.get("PATH")) or "").resolve(strict=True)==p,
            "secondary tool PATH differs: "+name)
        out[name]={"canonical":str(p),"sha256":actual}
    req(Path("/bin/sh").resolve(strict=True)==Path(out["sh"]["canonical"]),
        "explicit /bin/sh alias differs")
    scripts={}
    for rel,(size,sha) in GENERATOR_FILES.items():
        f=src/rel
        req(f.resolve(strict=True)==f and f.stat().st_size==size and
            s.fingerprint_file(f)==sha,"generator script changed: "+rel)
        scripts[rel]={"bytes":size,"sha256":sha}
    token=src/"protocol/design-tokens.toml"
    req(token.resolve(strict=True)==token,"token input not canonical")
    pnp=Path("/usr/share/hwdata/pnp.ids").resolve(strict=True)
    req(pnp.is_relative_to("/usr/share/hwdata") and stat.S_ISREG(pnp.lstat().st_mode),
        "PNP generator feed outside expected directory")
    return {"tools":out,"generator_scripts":scripts,
            "generator_feeds":{str(token):s.fingerprint_file(token),
                               "/usr/share/hwdata/pnp.ids":{"canonical":str(pnp),"sha256":s.fingerprint_file(pnp)}}}

def rsp_receipt(s,src,build,env,whole):
    # One exact Ninja-generated response file, never a generic @ exception.
    # compdb -x expands the edge's rspfile_content binding without executing it.
    req(len(whole)==519 and whole[RSP_LINE-1]==RSP_RAW_COMMAND,"response command differs")
    req(shlex.split(RSP_RAW_COMMAND)==["cc","@"+RSP_FILE],"unexpected response command form")
    refs=[(n,token) for n,line in enumerate(whole,1) for token in shlex.split(line)
          if token.startswith("@")]
    req(refs==[(RSP_LINE,"@"+RSP_FILE)],"unexpected response-file arguments")
    req(owned_out(build,RSP_TARGET) and owned_out(build,RSP_FILE),"response target/path not owned")
    p=build/RSP_FILE
    req(not p.exists() and not p.is_symlink(),"response file already exists before build")
    ninja=Path(shutil.which("ninja",path=env.get("PATH")) or "").resolve(strict=True)
    req(ninja==Path("/usr/bin/ninja"),"unexpected Ninja tool location")
    ninja_sha=s.fingerprint_file(ninja)
    # Exact actual rule from already pinned run191 build.ninja, observed in run202.
    lines=(build/"build.ninja").read_text().splitlines()
    matches=[j for j,v in enumerate(lines) if v=="rule "+RSP_RULE]
    req(len(matches)==1,"ambiguous linker rule")
    k=matches[0]
    bindings=[]
    for v in lines[k+1:]:
        if not v.startswith(" "): break
        bindings.append(v)
    req(tuple(bindings)==RSP_RULE_LINES,"response rule definition differs")
    edge=[v for v in lines if v.startswith("build "+RSP_TARGET+":")]
    req(len(edge)==1 and edge[0].startswith("build "+RSP_TARGET+": "+RSP_RULE+" "),
        "exact target edge differs")
    q=s.run([ninja,"-C",build,"-t","query",RSP_TARGET],env=env)
    query_sha=s.digest(q)
    qlines=q.decode(errors="strict").splitlines()
    req(qlines and qlines[0]==RSP_TARGET+":" and "  input: "+RSP_RULE in qlines,
        "response rule binding differs")
    raw=s.run([ninja,"-C",build,"-t","compdb","-x",RSP_RULE],env=env)
    rows=[x for x in json.loads(raw) if x.get("output")==RSP_TARGET]
    req(len(rows)==1 and all(x.get("directory")==str(build) for x in rows),"response compdb output/directory mismatch")
    commands={x["command"] for x in rows}
    req(len(commands)==1,"ambiguous response expansion")
    expanded=commands.pop()
    req(len(expanded.encode())==20153 and s.digest(expanded.encode())==RSP_EXPANDED_SHA,
        "expanded response command differs")
    argv=shlex.split(expanded)
    req(argv and argv[0]=="cc" and not any(x.startswith("@") for x in argv[1:]),
        "expanded response command executable or nested response")
    req(argv.count("-o")==1 and argv.index("-o")+1<len(argv) and
        argv[argv.index("-o")+1]==RSP_TARGET and owned_out(build,RSP_TARGET),
        "expanded response command output differs")
    req("-c" not in argv and "-shared" in argv,"expected single shared library link")
    req(len(argv)==293 and argv[:3]==["cc","-o",RSP_TARGET],"response argv shape differs")
    objects=argv[3:253]
    req(len(set(objects))==250 and all(o.startswith(RSP_TARGET+".p/") and o.endswith(".o")
        and owned_out(build,o) for o in objects),"response object path/shape differs")
    req(s.digest(("\n".join(objects)+"\n").encode())==RSP_OBJECTS_SHA,"response object order changed")
    # Prove each member is an explicit prior compiler output in this exact target graph.
    produced={}
    for line_no,line in enumerate(whole[:RSP_LINE-1],1):
        if s.classify(line)=="compiler_compile":
            v=shlex.split(line)
            req(v.count("-o")==1 and v.index("-o")+1<len(v),"prior compiler output unparsed")
            out=v[v.index("-o")+1]
            req(out not in produced and owned_out(build,out),"prior compiler output repeated/unowned")
            produced[out]=line_no
    req(all(o in produced for o in objects),"response object missing from exact earlier commands")
    ver=src/"compositor/subprojects/wlroots/wlroots.syms"
    req(ver.resolve(strict=True)==ver and stat.S_ISREG(ver.lstat().st_mode),"version script not owned regular")
    libliftoff="subprojects/libliftoff/libliftoff.so.0.5.0"
    req(owned_out(build,libliftoff),"response libliftoff path unowned")
    prior_links=[shlex.split(v) for v in whole[:RSP_LINE-1] if s.classify(v)=="compiler_link_or_probe"]
    req(sum(1 for v in prior_links if v.count("-o")==1 and v.index("-o")+1<len(v)
            and v[v.index("-o")+1]==libliftoff)==1,"expected libliftoff prior link missing")
    libpaths=["/usr/lib/"+name for name in RSP_LIBS]
    tail=["-flto=auto","-Wl,--as-needed","-Wl,--no-undefined","-Wl,-O1","-shared","-fPIC",
          "-Wl,-soname,libwlroots-0.20.so","-Wl,-rpath,$ORIGIN/../libliftoff",
          "-Wl,--start-group",libliftoff,"-Wl,--version-script,"+str(ver),
          libpaths[0],"-lm",*libpaths[1:4],"-lrt",*libpaths[4:],"-Wl,--end-group"]
    req(argv[253:]==tail,"response link flags/libraries differ")
    lib_receipt={}
    for name in libpaths:
        f=Path(name).resolve(strict=True)
        req((f.is_relative_to("/usr/lib") or f.is_relative_to("/usr/lib64")) and
            stat.S_ISREG(f.lstat().st_mode),"installed linker library not regular/in expected dir")
        lib_receipt[name]={"canonical":str(f),"sha256":s.fingerprint_file(f)}
    req(not p.exists() and not p.is_symlink(),"metadata unexpectedly created response file")
    return {"line":RSP_LINE,"target":RSP_TARGET,"response_file":RSP_FILE,"rule":RSP_RULE,
            "rule_bindings":bindings,"query_sha256":query_sha,
            "expanded_command_sha256":RSP_EXPANDED_SHA,"expanded_command":expanded,
            "expanded_argv_count":len(argv),"object_count":len(objects),
            "objects_sha256":RSP_OBJECTS_SHA,"prior_object_line_max":max(produced[o] for o in objects),
            "explicit_link_libraries":lib_receipt,
            "version_script":{"path":str(ver),"sha256":s.fingerprint_file(ver)},
            "ninja_sha256":ninja_sha,"compdb_matching_rows":len(rows)}

def preflight(head,audit_arg):
    repo,s=helper_repo(head)
    parent=own_dir(s,Path(os.environ["HOME"])/"audit")
    audit=own_dir(s,Path(audit_arg))
    req(audit==parent/AUDIT_NAME,"not exact run191 scratch")
    src=s.strict_dir(audit/"src")
    c=s.strict_dir(src/"compositor")
    build=s.strict_dir(c/"build-scroll-candidate")
    target=build/s.TARGET
    req(not target.exists() and not target.is_symlink(),"target already exists")
    baseline=s.baseline_snapshot()
    req(baseline["graph_sha256"]==BASE_GRAPH_SHA,"baseline graph no longer run191")
    s.verify_source(src,s.CAND,1)
    # Check all unknown files, including ignored ones. Only existing two vendor roots and
    # exact candidate build may have untracked entries. No source shadowing elsewhere.
    unknown=s.g(src,"ls-files","--others","-z").split(b"\0")
    prefixes=("compositor/subprojects/wlroots/","compositor/subprojects/libliftoff/","compositor/build-scroll-candidate/")
    wraplock=wraplock_receipt(s,src)
    req(os.fsencode(WRAPLOCK) in unknown,"expected run198 wraplock missing from untracked source inventory")
    extra=[os.fsdecode(x) for x in unknown if x and os.fsdecode(x)!=WRAPLOCK and
           not os.fsdecode(x).startswith(prefixes)]
    req(not extra,"untracked source outside exact planned paths: "+repr(extra[:8]))
    vendor=s.raw_json(s.manifest(c)[1])
    req(len(s.manifest(c)[1])==577 and s.digest(vendor)==FILES["vendor-source-manifest.json"][1],"candidate vendor manifest changed")
    req(s.raw_json(s.manifest(s.BASE_ROOT/"compositor")[1])==vendor,"original vendor manifest differs")
    for rel,(size,sha) in FILES.items():
        p=audit/rel
        req(p.resolve(strict=True)==p and p.stat().st_uid==os.geteuid() and
            stat.S_IMODE(p.stat().st_mode)==0o600 and p.stat().st_size==size and
            s.fingerprint_file(p)==sha,"run191 report mismatch: "+rel)
    for rel,sha in GRAPH_SHA.items():
        req((build/rel).resolve(strict=True)==build/rel and s.fingerprint_file(build/rel)==sha,"build graph changed: "+rel)
    runtime=own_dir(s,audit/"runtime"); cache=own_dir(s,audit/"cache")
    env=s.clean_env()
    env.update(XDG_RUNTIME_DIR=str(runtime),XDG_CACHE_HOME=str(cache))
    # Metadata only, no regeneration.
    for key,args in (("ninja-target-query.txt",["-t","query",s.TARGET]),
                     ("ninja-full-commands.txt",["-t","commands",s.TARGET]),
                     ("ninja-dry-plan.txt",["-n","-v",s.TARGET])):
        data=s.run(["ninja","-C",build,*args],env=env)
        req(s.digest(data)==FILES[key][1] and data==(audit/key).read_bytes(),"live graph differs: "+key)
    whole=(audit/"ninja-full-commands.txt").read_text().splitlines()
    dry=[]
    for line in (audit/"ninja-dry-plan.txt").read_text().splitlines():
        m=re.fullmatch(r"\[(\d+)/(\d+)\] (.+)",line)
        if m:
            req(int(m.group(1))==len(dry)+1 and int(m.group(2))==519,"dry sequence changed")
            dry.append(m.group(3))
    req(len(whole)==len(dry)==519 and collections.Counter(whole)==collections.Counter(dry),"command multiset differs")
    req(s.categories(whole)==s.categories(dry)==EXPECTED,"category count differs")
    rsp=rsp_receipt(s,src,build,env,whole)
    secondary=secondary_receipt(s,src,env)
    for rel,sha in GRAPH_SHA.items():
        req(s.fingerprint_file(build/rel)==sha,"graph changed during response inspection")
    req(wraplock_receipt(s,src)==wraplock,"wraplock changed during preflight")
    return repo,s,src,c,build,audit,env,baseline,whole,wraplock,rsp,secondary

def review(head,audit_arg,verbose):
    repo,s,src,c,build,audit,env,baseline,whole,wraplock,rsp,secondary=preflight(head,audit_arg)
    paths=collections.defaultdict(set); outputs=[]; custom=[]; tools={}; scripts={}; flags=set(); issues=[]
    for no,line in enumerate(whole,1):
        kind=s.classify(line)
        argv=shlex.split(rsp["expanded_command"] if no==RSP_LINE else line)
        compiler=kind.startswith("compiler_")
        if not compiler:
            custom.append({"line":no,"kind":kind,"command":line})
        # Tool inventory: first executable and ccache subcommand. Compound secondary
        # executables require human inspection of exact command, not inferred approval.
        heads=[argv[0]]+([argv[1]] if Path(argv[0]).name=="ccache" else [])
        for name in heads:
            if name not in tools:
                found=shutil.which(name,path=env.get("PATH"))
                if not found:
                    issues.append("unresolved leading tool: "+name); continue
                p=Path(found).resolve(strict=True)
                if not p.is_relative_to("/usr/bin") and not p.is_relative_to("/bin"):
                    issues.append("unexpected leading tool location: "+str(p))
                else:
                    tools[name]={"canonical":str(p),"sha256":s.fingerprint_file(p)}
        if compiler:
            if argv.count("-o")!=1 or argv.index("-o")==len(argv)-1:
                issues.append("compiler output unparsed line %d"%no)
            else:
                out=argv[argv.index("-o")+1]
                if not owned_out(build,out): issues.append("unowned compiler output line %d"%no)
                outputs.append((no,out))
            for a in argv[1:]:
                if a.startswith(("-fplugin","-specs","--specs","-wrapper","-B","@")):
                    issues.append("special compiler argument line %d: %s"%(no,a))
                if a.startswith("-") and not ("/" in a or a.startswith(("-D","-I","-L"))):
                    flags.add(a)
        elif kind=="protocol_scanner":
            if len(argv)<4 or not owned_out(build,argv[-1]):
                issues.append("scanner output unparsed or unowned line %d"%no)
            else: outputs.append((no,argv[-1]))
        # Exact Python generator file hashes. Read only script operands in own source.
        elif kind=="python_generator_review":
            if len(argv)<2:
                issues.append("generator missing script line %d"%no)
            else:
                p=(build/argv[1]).resolve(strict=True)
                if p.is_relative_to(src) and not p.is_relative_to(build):
                    scripts[str(p)]=s.fingerprint_file(p)
                else: issues.append("generator script not owned source line %d"%no)
        # Lexical path inventory (split compiler/include/link flags and comma forms).
        for a in argv:
            if a.startswith("-"):
                if a.startswith(("-I","-L","-F")): pieces=[a[2:]]
                elif a.startswith("-Wl,"): pieces=a[4:].split(",")
                elif "=" in a: pieces=[a.split("=",1)[1]]
                else: pieces=[]
            else: pieces=[a]
            for p in pieces:
                if p.startswith(("/","../","./")):
                    k,v=source_class(build,src,audit,p)
                    paths[k].add(v)
    report={"head":head,"stage1_head":STAGE1_HEAD,"target_head":s.CAND,
        "audit":str(audit),"wraplock":wraplock,"response_review":rsp,"secondary_review":secondary,"raw_plan_sha256":FILES["ninja-dry-plan.txt"][1],
        "commands_sha256":FILES["ninja-full-commands.txt"][1],"graph":GRAPH_SHA,
        "vendor":FILES["vendor-source-manifest.json"][1],"categories":EXPECTED,
        "tool_fingerprints":tools,"generator_script_fingerprints":scripts,
        "non_compiler_commands":custom,"compiler_and_scanner_outputs":outputs,
        "lexical_paths":{k:sorted(v) for k,v in sorted(paths.items())},
        "compiler_flags_without_paths":sorted(flags),"issues":issues}
    if verbose:
        # Full exact custom command lines, every observed lexical path and output. The
        # entire compiler plan remains bound by raw hash; no unchecked command allowed.
        s.emit("GRAPH_REVIEW",**report)
        s.emit("MANUAL_REVIEW_REQUIRED",review_sha256=s.digest(s.raw_json(report)),
              known_issues=len(issues),other_lexical_refs=len(paths["REVIEW_OTHER"]),
              interpretation="inspection only; manually account for custom commands/secondary tools, lexical references, output scopes and flags")
    req(s.baseline_snapshot()==baseline,"baseline changed during inspection")
    req(wraplock_receipt(s,src)==wraplock,"wraplock changed during review")
    req(not (build/RSP_FILE).exists() and not (build/RSP_FILE).is_symlink(),
        "unexpected response file after review")
    return report,(repo,s,src,c,build,audit,env,baseline,wraplock,rsp,secondary)

def main():
    p=argparse.ArgumentParser()
    p.add_argument("--helper-head",required=True);p.add_argument("--audit",required=True)
    a=p.parse_args(); review(a.helper_head,a.audit,True)
if __name__=="__main__":
    try: main()
    except Exception as e: print("GRAPH_REVIEW_STOP: "+str(e),file=sys.stderr);sys.exit(1)
