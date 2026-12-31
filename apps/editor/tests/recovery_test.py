"""A killed editor model must leave a recoverable draft without touching the source file."""
import os
import selectors
from contextlib import contextmanager
from pathlib import Path
from subprocess import PIPE, Popen, run
import sys
from tempfile import TemporaryDirectory

with TemporaryDirectory() as folder:
    source = Path(folder, "original.txt")
    source.write_bytes(b"original")
    with Popen([sys.argv[1], "edit", folder], stdout=PIPE) as child:
        try:
            if child.stdout.readline() != b"checkpoint\n":
                raise RuntimeError("Editor did not confirm a durable checkpoint")
        finally:
            child.kill()
            child.wait(timeout=5)
    run([sys.argv[1], "restore", folder], check=True, timeout=12)
    if source.read_bytes() != b"original":
        raise RuntimeError("Draft recovery changed the source")

with TemporaryDirectory() as folder:
    Path(folder, "original.txt").write_bytes(b"original")
    run([sys.argv[1], "conflict", folder], check=True, timeout=12)

with TemporaryDirectory() as folder:
    Path(folder, "original.txt").write_bytes(b"class A:\n pass\n")
    Path(folder, "next.md").write_bytes(b"before")
    run([sys.argv[1], "save-views", folder], check=True, timeout=12)
    Path(folder, "next.md").write_bytes(b"new")
    run([sys.argv[1], "restore-views", folder], check=True, timeout=12)
    run([sys.argv[1], "restore-open", folder], check=True, timeout=12)

for check in ("project","outline","outline-busy","closes","unreadable","follow"):
    with TemporaryDirectory() as folder:
        run([sys.argv[1],check,folder],check=True,timeout=12)

with TemporaryDirectory() as folder:
    run([sys.argv[1],"autosave",folder],check=True,timeout=40)

for check in ("close-save","close-window"):
    with TemporaryDirectory() as folder:
        Path(folder, "original.txt").write_bytes(b"original")
        run([sys.argv[1],check,folder],check=True,timeout=12)

with TemporaryDirectory() as folder:
    Path(folder, "original.txt").write_bytes(b"original")
    run([sys.argv[1],"close-cancel",folder],check=True,timeout=12)
    run([sys.argv[1],"kept",folder],check=True,timeout=12)

with TemporaryDirectory() as folder:
    Path(folder, "original.txt").write_bytes(b"original")
    run([sys.argv[1],"close-discard",folder],check=True,timeout=12)
    run([sys.argv[1],"discarded",folder],check=True,timeout=12)

# Exercise the production session and writer, not a substitute "touch the file" editor.

@contextmanager
def waiting(folder,*names,count=1):
    env=dict(os.environ,EXPECTED_TABS=str(count))
    with Popen([str(Path(sys.argv[1]).resolve()),"--wait",*names],cwd=folder,env=env,
               stdout=PIPE,stdin=PIPE,text=True) as child:
        try:
            def send(op="",exitcode=None):
                if op:
                    child.stdin.write(op+"\n")
                    child.stdin.flush()
                if exitcode is not None:
                    code=child.wait(timeout=10)
                    if code!=exitcode: raise RuntimeError(f"{op}: expected {exitcode}, got {code}")
                    return
                with selectors.DefaultSelector() as pipe:
                    pipe.register(child.stdout,selectors.EVENT_READ)
                    if not pipe.select(10) or child.stdout.readline()!="ready\n":
                        raise RuntimeError(f"editor failed before {op}")
            send()
            yield send,child
        finally:
            if child.poll() is None:
                child.kill()
                child.wait(timeout=5)

with TemporaryDirectory() as folder:
    path=Path(folder,"commit msg")
    path.write_bytes(b"existing")
    with waiting(folder,path.name) as (send,_):
        send("close",1)
    with waiting(folder,path.name) as (send,child):
        send("text cancelled")
        send("window")
        send("prompt")
        if child.poll() is not None: raise RuntimeError("closing the window did not wait for an answer")
        send("answer cancel")
        send("close")
        send("prompt")
        send("answer cancel")
        send("window")
        send("answer discard",1)
    if path.read_bytes()!=b"existing": raise RuntimeError("cancel wrote a draft to disk")
    with waiting(folder,path.name) as (send,_):
        send("text accepted")
        send("close")
        send("prompt")
        send("answer save",0)
    if path.read_bytes()!=b"accepted": raise RuntimeError("Save did not write the message")
    path.write_bytes(b"existing")
    with waiting(folder,path.name,"./"+path.name) as (send,_):
        send("save")
        send("window",0)
    with waiting(folder,path.name) as (send,_):
        send("save-as")
        send("close",1)
    with waiting(folder,path.name) as (send,_):
        send("save")
        send("text unsaved")
        send("close")
        send("answer discard",1)
    with waiting(folder,path.name) as (send,_):
        send("save")
        path.write_bytes(b"outside")
        send("close",1)
    with waiting(folder,path.name) as (first,a), waiting(folder,path.name) as (second,b):
        first("text first")
        second("text second")
        first("save-close",0)
        if b.poll() is not None: raise RuntimeError("one request released another")
        second("conflict")
        second("close")
        second("answer discard",1)
    if path.read_bytes()!=b"first": raise RuntimeError("stale writer overwrote the first edit")
    with waiting(folder,"--","-file",path.name,count=2) as (send,_):
        send("save-close")
        send("save-close",0)
    if not Path(folder,"-file").is_file(): raise RuntimeError("missing output file")
    with waiting(folder,path.name) as (send,child):
        send("text uncommitted")
        child.kill()
        if child.wait(timeout=5)==0 or path.read_bytes()!=b"first": raise RuntimeError("terminated edit reported success")
    client=Path(sys.argv[1]).resolve()
    for args,status in [([],2),(["--"],2),(["-unknown"],2),(["missing/subfile"],2),(["."],2)]:
        if run([client,"--wait",*args],cwd=folder,timeout=8).returncode!=status:
            raise RuntimeError(f"unexpected argument handling: {args}")
    path.write_bytes(b"x\0y")
    if run([client,"--wait",path.name],cwd=folder,timeout=8).returncode!=1 or path.read_bytes()!=b"x\0y":
        raise RuntimeError("binary file accepted")
