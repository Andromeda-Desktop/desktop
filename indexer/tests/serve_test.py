#!/usr/bin/env python3
# Starts `andromeda-index serve` on a temp home with no index: it must crawl, answer on its socket, find a file
# written after start within 1 s, and find words inside text, Office, EPUB, HTML and PDF files and in photo and audio
# metadata within 5 s.
import os
import resource
import shutil
import signal
import socket
import subprocess
import sys
import tempfile
import time
import zipfile

exe = sys.argv[1]
base = tempfile.mkdtemp(prefix="serve-test-")
home = os.path.join(base, "home")
env = dict(os.environ, HOME=home, XDG_STATE_HOME=os.path.join(base, "state"),
           XDG_RUNTIME_DIR=os.path.join(base, "run"))
os.makedirs(os.path.join(home, "Documents"))
os.makedirs(env["XDG_RUNTIME_DIR"])
open(os.path.join(home, "Documents", "quarterly-budget.ods"), "w").close()
docs = os.path.join(home, "Documents")


def archive(name, entries):
    with zipfile.ZipFile(os.path.join(docs, name), "w") as z:
        for entry, body in entries.items():
            z.writestr(entry, body)


archive("report.docx", {"word/document.xml": "<w:document><w:body><w:p><w:t>pangolin</w:t></w:p></w:body></w:document>"})
archive("minutes.odt", {"content.xml": "<office:text><text:p>narwhal&amp;co</text:p></office:text>"})
archive("novel.epub", {"OEBPS/ch1.xhtml": "<html><body><p>axolotl</p></body></html>"})
with open(os.path.join(docs, "page.html"), "w") as f:
    f.write("<html><script>var scriptonly = 1;</script><body><p>Caf\u00e9 tapir</p></body></html>")


def minimal_pdf(text):
    stream = f"BT /F1 12 Tf 72 712 Td ({text}) Tj ET".encode()
    objs = [b"<< /Type /Catalog /Pages 2 0 R >>", b"<< /Type /Pages /Kids [3 0 R] /Count 1 >>",
            b"<< /Type /Page /Parent 2 0 R /MediaBox [0 0 612 792] /Contents 4 0 R /Resources << /Font << /F1 5 0 R >> >> >>",
            b"<< /Length %d >>\nstream\n" % len(stream) + stream + b"\nendstream",
            b"<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>"]
    out, offsets = b"%PDF-1.4\n", []
    for i, body in enumerate(objs, 1):
        offsets.append(len(out))
        out += b"%d 0 obj\n" % i + body + b"\nendobj\n"
    xref = len(out)
    out += b"xref\n0 %d\n0000000000 65535 f \n" % (len(objs) + 1) + b"".join(b"%010d 00000 n \n" % o for o in offsets)
    out += b"trailer\n<< /Size %d /Root 1 0 R >>\nstartxref\n%d\n%%%%EOF\n" % (len(objs) + 1, xref)
    return out


with open(os.path.join(docs, "wide.txt"), "wb") as f:
    f.write("notes about the marmoset, saved as UTF-16 without a byte order mark\n".encode("utf-16-le"))
with open(os.path.join(docs, "scan.pdf"), "wb") as f:
    f.write(minimal_pdf("wombat"))
# Photo and audio metadata: a JPEG with an EXIF camera model and a WAV with title and artist tags.
media = []
if shutil.which("ffmpeg") and shutil.which("exiv2"):
    quiet = dict(stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, check=True)
    photo = os.path.join(docs, "holiday.jpg")
    subprocess.run(["ffmpeg", "-f", "lavfi", "-i", "color=c=blue:s=8x8", "-frames:v", "1", photo], **quiet)
    subprocess.run(["exiv2", "-M", "set Exif.Image.Model Ascii Okapicam", photo], **quiet)
    song = os.path.join(docs, "track01.wav")
    subprocess.run(["ffmpeg", "-f", "lavfi", "-i", "anullsrc=r=8000:cl=mono", "-t", "0.1",
                    "-metadata", "title=Narwhal Lullaby", "-metadata", "artist=Quetzal Choir", song], **quiet)
    media = [("okapicam", "holiday.jpg"), ("quetzal", "track01.wav")]
else:
    print("ffmpeg or exiv2 missing: photo and audio metadata not checked")
sock_path = os.path.join(env["XDG_RUNTIME_DIR"], "andromeda-index.sock")
failures = []


def check(ok, what):
    if not ok:
        failures.append(what)
        print("FAIL:", what, file=sys.stderr)


def ask(conn, line):
    conn.sendall(line.encode() + b"\n")
    data = b""
    while not data.endswith(b"\n\n") and data != b"\n":
        chunk = conn.recv(65536)
        if not chunk:
            break
        data += chunk
    return [r.split("\t") for r in data.decode().split("\n") if r]


daemon = subprocess.Popen([exe, "serve", home], env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
try:
    deadline = time.monotonic() + 10
    while not os.path.exists(sock_path) and time.monotonic() < deadline:
        time.sleep(0.02)
    conn = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    conn.settimeout(5)
    conn.connect(sock_path)

    def found_by_text(word, name, seconds):
        deadline = time.monotonic() + seconds
        while time.monotonic() < deadline:
            if any(r[0].endswith(name) and r[4] == "c" for r in ask(conn, f"query 20 {word}")):
                return True
            time.sleep(0.05)
        return False

    for word, name in [("pangolin", "report.docx"), ("narwhal", "minutes.odt"), ("axolotl", "novel.epub"),
                       ("wombat", "scan.pdf"), ("cafe tap", "page.html"), ("marmoset", "wide.txt")] + media:
        check(found_by_text(word, name, 5), f"{name} is found by a word inside")
    def passage(words, name):
        return ask(conn, f"passage {words}\t{os.path.join(docs, name)}")

    check(passage("marmo", "wide.txt") == [["notes about the marmoset, saved as UTF-16 without a byte order mark"]],
          "the line of a text file that matched")
    check(passage("WOMBAT", "scan.pdf") == [["wombat"]], "the line of a PDF that matched")
    check(passage("cafe", "page.html") == [["Caf\u00e9 tapir"]], "the line matches without accents")
    check(passage("zebra", "scan.pdf") == [], "no line without the word")
    check(passage("x", "missing.txt") == [], "no line of a missing file")
    check(ask(conn, f"passage import\t{os.path.abspath(__file__)}") == [], "no line of a file outside the index")
    # Requests behind a passage wait for it and are answered in order.
    conn.sendall(f"passage wombat\t{docs}/scan.pdf\nquery 20 pangolin\n".encode())
    data = b""
    while data.count(b"\n\n") < 2:
        data += conn.recv(65536)
    check(data.startswith(b"wombat\n\n") and b"report.docx" in data, "answers keep the order of the requests")
    check(not found_by_text("scriptonly", "page.html", 0.2), "script text is not indexed")

    rows = ask(conn, "query 20 budget")
    check([r[0] for r in rows] == [os.path.join(home, "Documents", "quarterly-budget.ods")], "crawled file is found")
    check(len(rows) == 1 and rows[0][2:] == ["0", "f", "n"], "row has size, kind and match")
    check(ask(conn, "nonsense") == [], "unknown request gets an empty answer")
    conn.sendall(b"load\nquery 20 budget\n")
    data = b""
    while not data.endswith(b"\n\n"):
        data += conn.recv(65536)
    check(data.startswith(b"\n/") and data.count(b"\n") == 3, "loading the names has an empty answer before the query's")

    open(os.path.join(home, "Documents", "fresh-invoice.pdf"), "w").close()
    written = time.monotonic()
    found = False
    while not found and time.monotonic() - written < 1.0:
        found = any(r[0].endswith("fresh-invoice.pdf") for r in ask(conn, "query 20 invoice"))
        time.sleep(0.02)
    check(found, "a new file is found within 1 s")

    with open(os.path.join(docs, "later.txt"), "w") as f:
        f.write("the quokkaberry harvest\n")
    check(found_by_text("quokkaberry", "later.txt", 5), "a new file is found by a word inside within 5 s")

    # All sounds of the user, and word of the next one.
    def every(kind):
        rows, after = ask(conn, f"every {kind} 0"), None
        at = rows[0][0]
        roots = [r[0][5:] for r in rows if r[0].startswith("root ")]
        files = [r[0] for r in rows if r[0].startswith("/")]
        while rows and rows[-1][0].startswith("more "):
            rows = ask(conn, "every {} {}".format(kind, rows[-1][0][5:]))
            files += [r[0] for r in rows if r[0].startswith("/")]
        return at, roots, sorted(files)

    songs = [f"{docs}/{name}" for name in ("one.mp3", "two.flac")]
    at, roots, files = every("audio")
    check(at.startswith("at ") and roots == [home] and not set(songs) & set(files), "the state, the home folder, the sounds")
    for song in songs:
        asked = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        asked.settimeout(5)
        asked.connect(sock_path)
        asked.sendall(f"changes audio {at[3:]}\nquery 20 pangolin\n".encode())
        with open(song, "w") as f:
            f.write("x")
        data = b""
        while data.count(b"\n\n") < 2:
            data += asked.recv(65536)
        news = data.split(b"\n")[0].decode()
        check(news.startswith("at ") and news != at and b"report.docx" in data, "word of a new sound, then the next answer")
        at, _, files = every("audio")
        check(song in files, "and it is there")
        asked.close()
    check(ask(conn, "changes audio 1")[0][0] == at, "an old state is answered at once")
    check(ask(conn, "every nonsense 0") == [] and ask(conn, "changes audio x") == [], "a wrong request gets an empty answer")
    # One that waits and hangs up leaves the others alone.
    asked = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    asked.connect(sock_path)
    asked.sendall(f"changes video {every('video')[0][3:]}\n".encode())
    asked.close()
    check(len(ask(conn, "query 20 pangolin")) == 1, "a client that hung up while it waited")
    conn.close()
finally:
    daemon.terminate()
    daemon.wait()
    shutil.rmtree(base)


# An index that is damaged behind its first pages is built again, once, and what is in it is found. The helper programs
# are not needed for that.
base = tempfile.mkdtemp(prefix="serve-test-")
home = os.path.join(base, "home")
env = dict(os.environ, HOME=home, XDG_STATE_HOME=os.path.join(base, "state"),
           XDG_RUNTIME_DIR=os.path.join(base, "run"))
os.makedirs(os.path.join(home, "Documents"))
os.makedirs(env["XDG_RUNTIME_DIR"])
for i in range(3000):
    open(os.path.join(home, "Documents", f"filler-{i}.bin"), "w").close()
quiet = dict(stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
db = os.path.join(base, "state", "andromeda", "index.db")
kept = os.path.join(base, "state", "andromeda", "other.txt")
try:
    subprocess.run([exe, "crawl", home], env=env, check=True, **quiet)
    open(kept, "w").close()

    # A crawl on a full disk leaves the index that is there, and nothing half done.
    def no_space():
        signal.signal(signal.SIGXFSZ, signal.SIG_IGN)
        resource.setrlimit(resource.RLIMIT_FSIZE, (65536, 65536))

    before = open(db, "rb").read()
    full = subprocess.run([exe, "crawl", home], env=env, preexec_fn=no_space, restore_signals=False, **quiet)
    check(full.returncode == 1, "a crawl on a full disk fails")
    check(open(db, "rb").read() == before and not os.path.exists(db + ".new"), "and leaves the index as it was")

    size = os.path.getsize(db)
    with open(db, "r+b") as f:
        f.seek(size // 4)
        f.write(b"\xff" * (size // 2))
    log = open(os.path.join(base, "log"), "w+")
    daemon = subprocess.Popen([exe, "serve", home], env=env, stdout=subprocess.PIPE, stderr=log, text=True)
    sock_path = os.path.join(env["XDG_RUNTIME_DIR"], "andromeda-index.sock")
    deadline = time.monotonic() + 10
    while not os.path.exists(sock_path) and time.monotonic() < deadline:
        time.sleep(0.02)
    conn = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    conn.settimeout(10)
    conn.connect(sock_path)
    check(all(ask(conn, f"query 5 filler-{i}.bin") for i in range(0, 3000, 100)), "every file is found again")
    check(daemon.poll() is None, "the daemon goes on")
    conn.close()
    daemon.terminate()
    out = daemon.communicate()[0]
    check(out.count(" files, ") == 1, "the index was built again once")
    check(os.path.exists(kept), "a file beside the index is left alone")
finally:
    daemon.kill()
    daemon.wait()
    shutil.rmtree(base)

print("PASS" if not failures else f"{len(failures)} failures")
sys.exit(1 if failures else 0)
