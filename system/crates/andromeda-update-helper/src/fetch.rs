//! libalpm's downloads through a person's proxy relay, as its fetch callback: libcurl, which libalpm uses itself, takes
//! a proxy only from this process's environment. Signatures and checksums stay libalpm's to check.

use std::cell::{Cell, RefCell};
use std::collections::HashMap;
use std::fs::{self, File, OpenOptions};
use std::io::{self, Read, Write};
use std::os::unix::fs::OpenOptionsExt as _;
use std::path::Path;
use std::rc::Rc;
use std::time::{Duration, SystemTime, UNIX_EPOCH};

use alpm::{Alpm, FetchResult};
use andromeda_rt::proxy::Relay;
use andromeda_rt::web;
use anyhow::{Context, Result, anyhow, bail, ensure};
use chrono::{DateTime, Utc};
use ureq::http::Response;
use ureq::tls::{PemItem, RootCerts};

/// libalpm's own limits, timeouts and count of failures.
const SIGNATURE_LIMIT: u64 = 16 * 1024;
const DATABASE_LIMIT: u64 = 128 * 1024 * 1024;
const WAIT: Duration = Duration::from_secs(10);
const SERVER_FAILURES: u32 = 3;
/// What libcurl trusts, with the certificates that the administrator added.
const CERTIFICATES: &str = "/etc/ssl/certs/ca-certificates.crt";

/// Hears a file's name and how many of its bytes are here.
pub type Listener = Rc<dyn Fn(&str, u64)>;

#[derive(Clone, Copy, PartialEq, Eq)]
enum Kind {
    Signature,
    Database,
    Package,
}

#[derive(Clone)]
pub struct Fetch(Rc<State>);

struct State {
    agent: ureq::Agent,
    /// `DisableDownloadTimeout` of pacman.conf.
    patient: Cell<bool>,
    /// Package file to its size in the database, which is its limit.
    sizes: RefCell<HashMap<String, u64>>,
    servers: RefCell<HashMap<String, u32>>,
    listener: RefCell<Option<Listener>>,
    failed: RefCell<Option<String>>,
}

impl Fetch {
    pub fn new(relay: &Relay) -> Result<Self> {
        let tls = web::tls(certificates().context(CERTIFICATES)?);
        let config = web::config().tls_config(tls).http_status_as_error(false);
        Ok(Self(Rc::new(State {
            agent: web::checked(config, relay).context("the proxy relay")?,
            patient: Cell::default(),
            sizes: RefCell::default(),
            servers: RefCell::default(),
            listener: RefCell::default(),
            failed: RefCell::default(),
        })))
    }

    /// Takes the place of libalpm's own downloader on `alpm`.
    pub fn attach(&self, conf: &pacmanconf::Config, alpm: &mut Alpm) -> Result<()> {
        self.0.patient.set(conf.disable_download_timeout);
        // The callback runs as root either way, and the sandbox user's empty folder would hide the old file from it.
        alpm.set_sandbox_user(None::<&str>).context("libalpm")?;
        alpm.set_fetch_cb(self.clone(), |url, folder, force, fetch| fetch.fetch(url, Path::new(folder), force));
        Ok(())
    }

    /// The packages that the transaction is about to download, and how large each may be.
    pub fn expect(&self, alpm: &Alpm) {
        let mut sizes = self.0.sizes.borrow_mut();
        for package in alpm.trans_add() {
            if let Some(file) = package.filename() {
                sizes.insert(file.to_owned(), u64::try_from(package.size()).unwrap_or(0));
            }
        }
    }

    /// `listener` hears how much of each package is here.
    pub fn watch(&self, listener: Listener) {
        *self.0.listener.borrow_mut() = Some(listener);
    }

    /// `error`, with why the last download failed when `last` says that one did.
    pub fn because(&self, error: anyhow::Error, last: alpm::Error) -> anyhow::Error {
        let download = matches!(last, alpm::Error::ExternalDownload | alpm::Error::Retrieve);
        match &*self.0.failed.borrow() {
            Some(why) if download => anyhow!("{error:#}: {why}"),
            _ => error,
        }
    }

    /// The file at `url` into `folder`, under the last part of the address. libalpm asks the next server on an error.
    fn fetch(&self, url: &str, folder: &Path, force: bool) -> FetchResult {
        let server = url.split_once("://").map_or(url, |(_, rest)| rest.split('/').next().unwrap_or(rest));
        let name = url.rsplit('/').next().unwrap_or_default();
        if matches!(name, "" | "." | "..") {
            log::warn!("no file name in {url}");
            return FetchResult::Err;
        }
        let extension = Path::new(name).extension().and_then(|e| e.to_str());
        let kind = match extension {
            Some("sig") => Kind::Signature,
            Some("db" | "files") => Kind::Database,
            _ => Kind::Package,
        };
        if self.0.servers.borrow().get(server).is_some_and(|failures| *failures >= SERVER_FAILURES) {
            return FetchResult::Err;
        }
        match self.get(url, folder, name, kind, force) {
            Ok(done) => {
                if kind != Kind::Signature {
                    self.0.failed.borrow_mut().take();
                }
                done
            }
            Err(e) => {
                let why = format!("{name} from {server}: {e:#}");
                // A signature that is not there is the rule for a repository that signs none.
                if kind == Kind::Signature {
                    log::debug!("{why}");
                } else {
                    log::warn!("{why}");
                    *self.0.servers.borrow_mut().entry(server.to_owned()).or_default() += 1;
                }
                *self.0.failed.borrow_mut() = Some(why);
                FetchResult::Err
            }
        }
    }

    fn get(&self, url: &str, folder: &Path, name: &str, kind: Kind, force: bool) -> Result<FetchResult> {
        let target = folder.join(name);
        let part = folder.join(format!("{name}.part"));
        // What is here already; `force` asks for it anew. A signature always comes anew.
        let here = fs::metadata(&target).ok().filter(|about| about.len() > 0).and_then(|about| about.modified().ok());
        let since = here.filter(|_| !force && kind != Kind::Signature);
        let limit = match kind {
            Kind::Signature => Some(SIGNATURE_LIMIT),
            Kind::Database => Some(DATABASE_LIMIT),
            Kind::Package => {
                let size = self.0.sizes.borrow().get(name).copied();
                Some(size.context("not a package of this transaction")?).filter(|size| *size > 0)
            }
        };
        if let Some(source) = url.strip_prefix("file://") {
            return copy(Path::new(source), &target, &part, since, limit);
        }
        ensure!(url.starts_with("http://") || url.starts_with("https://"), "only http, https and file addresses");
        let resumes = kind == Kind::Package && since.is_none();
        let mut have = if resumes { fs::metadata(&part).map_or(0, |about| about.len()) } else { 0 };
        let mut response = self.ask(url, since, have)?;
        if response.status().as_u16() == 416 && have > 0 {
            fs::remove_file(&part)?;
            have = 0;
            response = self.ask(url, since, have)?;
        }
        match response.status().as_u16() {
            304 if since.is_some() => return Ok(FetchResult::FileExists),
            206 if have > 0 => {
                let range = header(&response, "content-range").unwrap_or_default();
                if !range.starts_with(&format!("bytes {have}-")) {
                    fs::remove_file(&part)?;
                    bail!("the server sent another part than the one asked for: {range}");
                }
            }
            200 | 203 => have = 0,
            status => bail!("the server answered {status}{}", said(&mut response)),
        }
        let modified = header(&response, "last-modified")
            .and_then(|date| DateTime::parse_from_rfc2822(date).ok())
            .map(SystemTime::from);
        if since.is_some_and(|since| modified.is_some_and(|modified| seconds(modified) <= seconds(since))) {
            return Ok(FetchResult::FileExists);
        }
        let file = self.receive(&mut response, &part, have, limit, (kind == Kind::Package).then_some(name));
        let file = match file {
            Ok(file) => file,
            Err(e) => {
                // A started package stays, to be resumed.
                if (kind != Kind::Package || fs::metadata(&part).is_ok_and(|about| about.len() == 0))
                    && let Err(left) = fs::remove_file(&part)
                    && left.kind() != io::ErrorKind::NotFound
                {
                    log::warn!("{}: {left}", part.display());
                }
                return Err(e);
            }
        };
        put(&file, &part, &target, modified)?;
        Ok(FetchResult::Ok)
    }

    fn ask(&self, url: &str, since: Option<SystemTime>, have: u64) -> Result<Response<ureq::Body>> {
        let mut request = self.0.agent.get(url);
        if let Some(since) = since {
            let date = DateTime::<Utc>::from(since).format("%a, %d %b %Y %H:%M:%S GMT").to_string();
            request = request.header("if-modified-since", date);
        }
        if have > 0 {
            request = request.header("range", format!("bytes={have}-"));
        }
        if !self.0.patient.get() {
            request = request.config().timeout_connect(Some(WAIT)).timeout_per_read(Some(WAIT)).build();
        }
        Ok(request.call()?)
    }

    /// The body after the first `have` bytes of `part`, held to `limit`.
    fn receive(
        &self,
        response: &mut Response<ureq::Body>,
        part: &Path,
        have: u64,
        limit: Option<u64>,
        package: Option<&str>,
    ) -> Result<File> {
        let length = response.body().content_length();
        let too_large = |bytes: u64| limit.is_some_and(|most| bytes > most);
        if length.is_some_and(|length| too_large(have.saturating_add(length))) {
            discard(part)?;
            bail!("larger than expected");
        }
        let mut file = create(part, have > 0)?;
        let listener = self.0.listener.borrow().clone();
        let mut body = response.body_mut().as_reader();
        let mut piece = vec![0; 1 << 16];
        let mut got = 0;
        loop {
            let n = body.read(&mut piece)?;
            if n == 0 {
                break;
            }
            got += n as u64;
            if too_large(have + got) {
                discard(part)?;
                bail!("larger than expected");
            }
            file.write_all(&piece[..n])?;
            if let (Some(listener), Some(name)) = (&listener, package) {
                listener(name, got);
            }
        }
        if let Some(length) = length {
            ensure!(got == length, "cut off after {got} of {length} bytes");
        }
        Ok(file)
    }
}

fn certificates() -> Result<RootCerts> {
    let pem = fs::read(CERTIFICATES)?;
    let mut certificates = Vec::new();
    for item in ureq::tls::parse_pem(&pem) {
        if let PemItem::Certificate(certificate) = item? {
            certificates.push(certificate);
        }
    }
    ensure!(!certificates.is_empty(), "no certificates");
    Ok(RootCerts::new_with_certs(&certificates))
}

fn header<'a>(response: &'a Response<ureq::Body>, name: &str) -> Option<&'a str> {
    response.headers().get(name)?.to_str().ok()
}

/// The first line of an error's body, which is where the relay says why.
fn said(response: &mut Response<ureq::Body>) -> String {
    let mut text = Vec::new();
    if let Err(e) = response.body_mut().as_reader().take(200).read_to_end(&mut text) {
        log::debug!("the server's reason: {e}");
    }
    let text = String::from_utf8_lossy(&text);
    match text.lines().next().map(str::trim) {
        Some(line) if !line.is_empty() && !line.starts_with('<') => format!(": {line}"),
        _ => String::new(),
    }
}

fn seconds(time: SystemTime) -> u64 {
    time.duration_since(UNIX_EPOCH).map_or(0, |since| since.as_secs())
}

/// Never through a link.
fn create(part: &Path, append: bool) -> Result<File> {
    let nofollow = i32::try_from(rustix::fs::OFlags::NOFOLLOW.bits())?;
    let mut options = OpenOptions::new();
    options.create(true).write(true).append(append).truncate(!append).mode(0o644).custom_flags(nofollow);
    options.open(part).with_context(|| part.display().to_string())
}

fn discard(part: &Path) -> Result<()> {
    match fs::remove_file(part) {
        Err(e) if e.kind() != io::ErrorKind::NotFound => Err(e).with_context(|| part.display().to_string()),
        _ => Ok(()),
    }
}

/// The whole file takes its name, with the server's time: the next check of the database asks by it.
fn put(file: &File, part: &Path, target: &Path, modified: Option<SystemTime>) -> Result<()> {
    if let Some(modified) = modified {
        file.set_modified(modified)?;
    }
    fs::rename(part, target).with_context(|| target.display().to_string())
}

/// A `file://` server, which libcurl reads too.
fn copy(
    source: &Path,
    target: &Path,
    part: &Path,
    since: Option<SystemTime>,
    limit: Option<u64>,
) -> Result<FetchResult> {
    let mut from = File::open(source).with_context(|| source.display().to_string())?;
    let about = from.metadata()?;
    let modified = about.modified()?;
    if since.is_some_and(|since| seconds(modified) <= seconds(since)) {
        return Ok(FetchResult::FileExists);
    }
    ensure!(limit.is_none_or(|most| about.len() <= most), "larger than expected");
    let mut file = create(part, false)?;
    io::copy(&mut from, &mut file)?;
    put(&file, part, target, Some(modified))?;
    Ok(FetchResult::Ok)
}

/// A proxy relay, or a server, of this process's own for the tests.
#[cfg(test)]
#[allow(clippy::unwrap_used)]
pub(crate) mod fake {
    use std::io::{BufRead, BufReader};
    use std::net::{SocketAddr, TcpListener, TcpStream};
    use std::os::fd::OwnedFd;
    use std::path::PathBuf;
    use std::sync::{Arc, Mutex};

    use rustix::net::{AddressFamily, SocketType, bind, getsockname, socket};

    use super::*;

    /// The host that the relay reaches; any other one is a 502.
    pub const HOST: &str = "repo.invalid";

    #[derive(Default)]
    struct Seen {
        requests: Vec<String>,
        /// The file that the connection drops in the middle of.
        cut: Option<String>,
    }

    /// Serves the files of a folder by their names: as the relay for `HOST`, or as a server itself.
    pub struct Server {
        pub at: SocketAddr,
        seen: Arc<Mutex<Seen>>,
    }

    impl Server {
        pub fn new(address: &str, folder: PathBuf) -> Self {
            let listener = TcpListener::bind((address, 0)).unwrap();
            let at = listener.local_addr().unwrap();
            let seen = Arc::new(Mutex::new(Seen::default()));
            let shared = seen.clone();
            std::thread::spawn(move || {
                for stream in listener.incoming().map_while(Result::ok) {
                    // A client that is done may close first.
                    let _ = serve(stream, &folder, &shared);
                }
            });
            Self { at, seen }
        }

        /// Each request so far: its line, then its headers, their names in lower case.
        pub fn requests(&self) -> Vec<String> {
            self.seen.lock().unwrap().requests.clone()
        }

        /// The requests for the file `name`.
        pub fn asked(&self, name: &str) -> Vec<String> {
            let line = format!("/{name} HTTP/1.1");
            let asked = |request: &String| request.lines().next().is_some_and(|first| first.ends_with(&line));
            self.requests().into_iter().filter(asked).collect()
        }

        pub fn forget(&self) {
            self.seen.lock().unwrap().requests.clear();
        }

        pub fn cut(&self, name: Option<&str>) {
            self.seen.lock().unwrap().cut = name.map(str::to_owned);
        }

        pub fn relay(&self) -> Relay {
            relay_at(self.at.port())
        }
    }

    fn head(reader: &mut impl BufRead) -> io::Result<String> {
        let mut request = String::new();
        loop {
            let mut line = String::new();
            if reader.read_line(&mut line)? <= 2 {
                return Ok(request);
            }
            match line.split_once(": ") {
                Some((name, value)) if !request.is_empty() => {
                    request.extend([&name.to_ascii_lowercase(), ": ", value]);
                }
                _ => request.push_str(&line),
            }
        }
    }

    fn serve(mut stream: TcpStream, folder: &Path, seen: &Mutex<Seen>) -> io::Result<()> {
        let mut reader = BufReader::new(stream.try_clone()?);
        let request = head(&mut reader)?;
        // As many proxies do, this one tunnels to port 443 only, and nothing here is https: plain http must be asked
        // for by its whole address.
        if request.starts_with("CONNECT ") {
            return stream.write_all(b"HTTP/1.1 403 Forbidden\r\nContent-Length: 0\r\n\r\n");
        }
        let target = request.split_whitespace().nth(1).unwrap_or_default().to_owned();
        let header =
            |name: &str| request.lines().find_map(|line| line.strip_prefix(name)?.strip_prefix(':')).map(str::trim);
        let name = target.rsplit('/').next().unwrap_or_default();
        let reached = target.starts_with('/') || target.starts_with(&format!("http://{HOST}/"));
        let cut = seen.lock().unwrap().cut.as_deref() == Some(name);
        let file = folder.join(name);
        let answer = |status: &str, extra: &str, body: &[u8], length: usize| {
            let head = format!("HTTP/1.1 {status}\r\nContent-Length: {length}\r\nConnection: close\r\n{extra}\r\n");
            [head.as_bytes(), body].concat()
        };
        let reply = if !reached {
            answer("502 Bad Gateway", "", b"no such host\n", 13)
        } else if let Ok(content) = fs::read(&file) {
            let modified = fs::metadata(&file)?.modified()?;
            let date = DateTime::<Utc>::from(modified).format("%a, %d %b %Y %H:%M:%S GMT").to_string();
            let dated = format!("Last-Modified: {date}\r\n");
            let since = header("if-modified-since").and_then(|since| DateTime::parse_from_rfc2822(since).ok());
            let from = header("range").and_then(|range| range.strip_prefix("bytes=")?.strip_suffix('-')?.parse().ok());
            if since.is_some_and(|since| seconds(modified) <= seconds(since.into())) {
                answer("304 Not Modified", &dated, b"", 0)
            } else if let Some(from) = from {
                let from: usize = from;
                if from >= content.len() {
                    answer("416 Range Not Satisfiable", "", b"", 0)
                } else {
                    let range =
                        format!("{dated}Content-Range: bytes {from}-{}/{}\r\n", content.len() - 1, content.len());
                    answer("206 Partial Content", &range, &content[from..], content.len() - from)
                }
            } else {
                let body = if cut { &content[..content.len() / 2] } else { &content[..] };
                answer("200 OK", &dated, body, content.len())
            }
        } else {
            answer("404 Not Found", "", b"", 0)
        };
        seen.lock().unwrap().requests.push(request);
        stream.write_all(&reply)
    }

    /// The relay whose address file names `port`.
    pub fn relay_at(port: u16) -> Relay {
        let run = tempfile::tempdir().unwrap();
        let uid = rustix::process::getuid().as_raw();
        let folder = run.path().join(uid.to_string()).join("andromeda-proxy");
        fs::create_dir_all(&folder).unwrap();
        fs::write(folder.join("address"), format!("http://127.0.0.1:{port}\n")).unwrap();
        Relay::find(run.path(), uid, |_| None).unwrap()
    }

    /// A relay that refuses, on a port held so that nothing else gets it.
    pub fn dead() -> (OwnedFd, Relay) {
        let held = socket(AddressFamily::INET, SocketType::STREAM, None).unwrap();
        bind(&held, &SocketAddr::from(([127, 0, 0, 1], 0))).unwrap();
        let port = SocketAddr::try_from(getsockname(&held).unwrap()).unwrap().port();
        (held, relay_at(port))
    }
}

#[cfg(test)]
#[allow(clippy::unwrap_used)]
mod tests {
    use super::fake::Server;
    use super::*;

    /// A server's folder, a folder to download into, and the callback that goes through the relay for them.
    struct Downloads {
        dir: tempfile::TempDir,
        relay: Server,
        fetch: Fetch,
    }

    impl Downloads {
        fn new() -> Self {
            let dir = tempfile::tempdir().unwrap();
            fs::create_dir(dir.path().join("repo")).unwrap();
            fs::create_dir(dir.path().join("here")).unwrap();
            let relay = Server::new("127.0.0.1", dir.path().join("repo"));
            let fetch = Fetch::new(&relay.relay()).unwrap();
            Self { dir, relay, fetch }
        }

        fn offer(&self, name: &str, content: &[u8]) {
            fs::write(self.dir.path().join("repo").join(name), content).unwrap();
        }

        fn here(&self, name: &str) -> Option<Vec<u8>> {
            fs::read(self.dir.path().join("here").join(name)).ok()
        }

        fn get(&self, url: &str) -> FetchResult {
            self.fetch.fetch(url, &self.dir.path().join("here"), false)
        }

        fn name(&self, name: &str) -> FetchResult {
            self.get(&format!("http://{}/repo/{name}", fake::HOST))
        }
    }

    #[test]
    fn a_database_comes_whole_with_the_servers_time_and_not_again_while_it_is_current() {
        let downloads = Downloads::new();
        downloads.offer("core.db", b"first");
        assert_eq!(downloads.name("core.db"), FetchResult::Ok);
        assert_eq!(downloads.here("core.db").unwrap(), b"first");
        assert!(downloads.here("core.db.part").is_none());
        assert!(downloads.relay.requests()[0].starts_with("GET http://repo.invalid/repo/core.db HTTP/1.1\r\n"));
        let time = |folder: &str| fs::metadata(downloads.dir.path().join(folder).join("core.db")).unwrap().modified();
        assert_eq!(seconds(time("here").unwrap()), seconds(time("repo").unwrap()));

        assert_eq!(downloads.name("core.db"), FetchResult::FileExists);
        assert!(downloads.relay.asked("core.db")[1].contains("\nif-modified-since:"));
        // A forced refresh asks for it anew.
        downloads.relay.forget();
        let folder = downloads.dir.path().join("here");
        let url = format!("http://{}/repo/core.db", fake::HOST);
        assert_eq!(downloads.fetch.fetch(&url, &folder, true), FetchResult::Ok);
        assert!(!downloads.relay.requests()[0].contains("if-modified-since"));
    }

    #[test]
    fn a_signature_comes_anew_and_is_held_to_its_limit() {
        let downloads = Downloads::new();
        downloads.offer("core.db.sig", b"signed");
        assert_eq!(downloads.name("core.db.sig"), FetchResult::Ok);
        assert_eq!(downloads.name("core.db.sig"), FetchResult::Ok);
        assert!(!downloads.relay.requests()[1].contains("if-modified-since"));
        downloads.offer("extra.db.sig", &vec![0; 16 * 1024 + 1]);
        assert_eq!(downloads.name("extra.db.sig"), FetchResult::Err);
        assert!(downloads.here("extra.db.sig").is_none() && downloads.here("extra.db.sig.part").is_none());
    }

    #[test]
    fn a_database_that_is_cut_off_or_missing_leaves_the_old_one() {
        let downloads = Downloads::new();
        downloads.offer("core.db", b"first");
        assert_eq!(downloads.name("core.db"), FetchResult::Ok);
        downloads.offer("core.db", b"the second one");
        let later = SystemTime::now() + Duration::from_secs(60);
        File::options()
            .write(true)
            .open(downloads.dir.path().join("repo/core.db"))
            .unwrap()
            .set_modified(later)
            .unwrap();
        downloads.relay.cut(Some("core.db"));
        assert_eq!(downloads.name("core.db"), FetchResult::Err);
        assert_eq!(downloads.here("core.db").unwrap(), b"first");
        assert!(downloads.here("core.db.part").is_none());
        assert_eq!(downloads.name("gone.db"), FetchResult::Err);
        assert!(downloads.here("gone.db").is_none() && downloads.here("gone.db.part").is_none());
    }

    #[test]
    fn nothing_is_written_outside_the_folder_or_through_a_link() {
        let downloads = Downloads::new();
        downloads.offer("core.db", b"first");
        for url in ["http://repo.invalid/repo/..", "http://repo.invalid/repo/.", "http://repo.invalid/repo/"] {
            assert_eq!(downloads.get(url), FetchResult::Err, "{url}");
        }
        assert!(downloads.relay.requests().is_empty());
        let other = downloads.dir.path().join("other");
        fs::write(&other, b"untouched").unwrap();
        std::os::unix::fs::symlink(&other, downloads.dir.path().join("here/core.db.part")).unwrap();
        assert_eq!(downloads.name("core.db"), FetchResult::Err);
        assert_eq!(fs::read(&other).unwrap(), b"untouched");
    }

    #[test]
    fn a_server_that_keeps_failing_is_left_alone_and_another_is_not() {
        let downloads = Downloads::new();
        downloads.offer("core.db", b"first");
        for name in ["a.db", "b.db", "c.db", "d.db"] {
            assert_eq!(downloads.get(&format!("http://bad.invalid/{name}")), FetchResult::Err);
        }
        assert_eq!(downloads.relay.requests().len(), 3);
        assert_eq!(downloads.name("core.db"), FetchResult::Ok);
    }

    #[test]
    fn a_folder_as_a_server_is_read_and_skipped_while_it_is_current() {
        let downloads = Downloads::new();
        downloads.offer("core.db", b"first");
        let url = format!("file://{}/repo/core.db", downloads.dir.path().display());
        assert_eq!(downloads.get(&url), FetchResult::Ok);
        assert_eq!(downloads.here("core.db").unwrap(), b"first");
        assert_eq!(downloads.get(&url), FetchResult::FileExists);
        assert!(downloads.relay.requests().is_empty());
    }

    #[test]
    fn the_reason_of_a_failed_download_is_told() {
        let downloads = Downloads::new();
        assert_eq!(downloads.get("http://bad.invalid/core.db"), FetchResult::Err);
        let told = downloads.fetch.because(anyhow!("commit"), alpm::Error::ExternalDownload).to_string();
        assert_eq!(told, "commit: core.db from bad.invalid: the server answered 502: no such host");
        let other = downloads.fetch.because(anyhow!("commit"), alpm::Error::DiskSpace);
        assert_eq!(other.to_string(), "commit");
    }
}
