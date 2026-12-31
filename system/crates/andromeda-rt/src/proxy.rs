//! The proxy relay (andromeda-proxy) of a person, for the downloads made for them. Its address is a file in their
//! runtime folder, beside the addresses it has had there.

use std::ffi::OsString;
use std::fs::File;
use std::io::{self, Read as _};
#[cfg(feature = "peer")]
use std::net::{Ipv4Addr, SocketAddr, SocketAddrV4};
use std::os::unix::fs::MetadataExt as _;
use std::path::Path;
#[cfg(feature = "peer")]
use std::time::{Duration, Instant};

use nix::fcntl::{AT_FDCWD, OFlag, openat};
use nix::sys::stat::Mode;

const RUN: &str = "/run/user";
const PROXY_VARS: [&str; 6] = ["http_proxy", "HTTP_PROXY", "https_proxy", "HTTPS_PROXY", "all_proxy", "ALL_PROXY"];
/// The one that ureq reads first comes first.
const DIRECT_VARS: [&str; 2] = ["NO_PROXY", "no_proxy"];
/// This computer's own addresses never go through the relay.
const OWN: &str = "localhost,127.0.0.1,::1";
/// Longer than any address the relay writes.
const LIMIT: u64 = 64;
/// The file of the addresses that the session's relay has had, one a line.
pub const PORTS: &str = "ports";
/// How many of them the relay keeps: the newest.
pub const PORTS_KEPT: usize = 32;
/// Longer than a list of that many.
const PORTS_LIMIT: u64 = 1024;
/// How long a connection to the relay may stay without an owner the kernel can name.
#[cfg(feature = "peer")]
const ACCEPT_WAIT: Duration = Duration::from_secs(5);

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Relay {
    port: u16,
    /// Whose relay it is.
    uid: u32,
    /// The lists of direct hosts that the environment has in `DIRECT_VARS`, which stay.
    direct: [Option<String>; 2],
}

impl Relay {
    /// The relay of the person this process runs as.
    #[must_use]
    pub fn own() -> Option<Self> {
        Self::of(nix::unistd::getuid().as_raw())
    }

    /// The relay of the person `uid`. `None` without one, and when this process's environment names another proxy: an
    /// address that the relay has had is not one, as a process that started then still holds it.
    #[must_use]
    pub fn of(uid: u32) -> Option<Self> {
        Self::find(Path::new(RUN), uid, |name| std::env::var_os(name))
    }

    /// `of` with the runtime folders under `run` and the environment `env`.
    pub fn find(run: &Path, uid: u32, env: impl Fn(&str) -> Option<OsString>) -> Option<Self> {
        let port = match read(run, uid, "address", LIMIT, port_of) {
            Ok(port) => port?,
            Err(e) => {
                log::warn!("the proxy relay's address of user {uid}: {e}");
                return None;
            }
        };
        let set = |name: &str| env(name).filter(|value| !value.is_empty());
        let direct = DIRECT_VARS.map(|name| set(name).filter(|list| *list != *OWN));
        let direct = direct.map(|list| list.map(|list| list.to_string_lossy().into_owned()));
        let relay = Self { port, uid, direct };
        let url = relay.url();
        let mut others = PROXY_VARS.iter().filter_map(|name| set(name)).filter(|value| *value != *url).peekable();
        if others.peek().is_some() {
            let had = match read(run, uid, PORTS, PORTS_LIMIT, ports) {
                Ok(had) => had.unwrap_or_default(),
                Err(e) => {
                    log::warn!("the proxy relay's former addresses of user {uid}: {e}");
                    Vec::new()
                }
            };
            if !others.all(|value| had.iter().any(|&port| *value == *address(port))) {
                return None;
            }
        }
        Some(relay)
    }

    #[must_use]
    pub fn url(&self) -> String {
        address(self.port)
    }

    /// What a child process needs to use the relay. A list of direct hosts that is set stays.
    #[must_use]
    pub fn variables(&self) -> Vec<(&'static str, String)> {
        let direct = DIRECT_VARS.iter().zip(&self.direct).filter(|(_, set)| set.is_none());
        let proxy = PROXY_VARS.iter().map(|&name| (name, self.url()));
        proxy.chain(direct.map(|(&name, _)| (name, OWN.to_owned()))).collect()
    }
}

/// The port is free for any user once the person's relay is gone, and a root process must not download what another
/// user serves there: who is at the port is asked from the kernel.
#[cfg(feature = "peer")]
impl Relay {
    /// An error unless the person is who listens at the relay's address.
    pub fn listening(&self) -> io::Result<()> {
        self.theirs(crate::peer::listener(self.address())?)
    }

    /// An error unless the person holds the other end of the connection that `client` made to the relay's address.
    pub(crate) fn took(&self, client: SocketAddr) -> io::Result<()> {
        let started = Instant::now();
        loop {
            let owner = crate::peer::other_end(self.address().into(), client)?;
            // Without a name yet, the accept is waited for.
            if owner.is_some() || started.elapsed() > ACCEPT_WAIT {
                return self.theirs(owner);
            }
            std::thread::sleep(Duration::from_millis(1));
        }
    }

    pub(crate) fn address(&self) -> SocketAddrV4 {
        SocketAddrV4::new(Ipv4Addr::LOCALHOST, self.port)
    }

    fn theirs(&self, owner: Option<u32>) -> io::Result<()> {
        let (kind, who) = match owner {
            Some(uid) if uid == self.uid => return Ok(()),
            Some(_) => (io::ErrorKind::PermissionDenied, "another user's program listens"),
            None => (io::ErrorKind::ConnectionRefused, "nothing listens"),
        };
        Err(io::Error::new(kind, format!("{who} at the proxy relay's address {}", self.url())))
    }
}

/// `Relay::variables` of this process's own person, for a child; nothing without a relay.
#[must_use]
pub fn own_variables() -> Vec<(&'static str, String)> {
    Relay::own().map(|relay| relay.variables()).unwrap_or_default()
}

#[cfg(feature = "ureq")]
impl Relay {
    pub fn proxy(&self) -> Result<ureq::Proxy, ureq::Error> {
        let mut proxy = ureq::Proxy::builder(ureq::ProxyProtocol::Http).host("127.0.0.1").port(self.port);
        let direct = self.direct.iter().flatten().next().map_or(OWN, String::as_str);
        for host in direct.split(',').map(str::trim).filter(|host| !host.is_empty()) {
            proxy = proxy.no_proxy(host);
        }
        proxy.build()
    }
}

/// `request` through the relay of this process's own person, as it is at this moment; without one it goes as ureq
/// reads the environment.
#[cfg(feature = "ureq")]
pub fn follow<B>(request: ureq::RequestBuilder<B>) -> Result<ureq::RequestBuilder<B>, ureq::Error> {
    through(Relay::own().as_ref(), request)
}

#[cfg(feature = "ureq")]
fn through<B>(relay: Option<&Relay>, request: ureq::RequestBuilder<B>) -> Result<ureq::RequestBuilder<B>, ureq::Error> {
    Ok(match relay {
        Some(relay) => request.config().proxy(Some(relay.proxy()?)).build(),
        None => request,
    })
}

/// What `parse` finds in `<run>/<uid>/andromeda-proxy/<name>`; `None` without the file. The person can change what is
/// under their runtime folder, so no step there may be a link, and the file must be theirs.
fn read<T>(run: &Path, uid: u32, name: &str, limit: u64, parse: fn(&[u8]) -> Option<T>) -> io::Result<Option<T>> {
    let mut file = match open(run, uid, name) {
        Err(e) if e.kind() == io::ErrorKind::NotFound => return Ok(None),
        opened => opened?,
    };
    let about = file.metadata()?;
    if !about.is_file() {
        return Err(io::Error::other("not a file"));
    }
    if about.uid() != uid {
        return Err(io::Error::other("owned by another user"));
    }
    let mut content = Vec::new();
    file.by_ref().take(limit + 1).read_to_end(&mut content)?;
    let whole = u64::try_from(content.len()).is_ok_and(|length| length <= limit);
    let found = whole.then(|| parse(&content)).flatten();
    found.map(Some).ok_or_else(|| io::Error::other("not exactly http://127.0.0.1:<port>"))
}

fn open(run: &Path, uid: u32, name: &str) -> io::Result<File> {
    let folder = OFlag::O_DIRECTORY | OFlag::O_NOFOLLOW | OFlag::O_CLOEXEC;
    let runtime = openat(AT_FDCWD, &run.join(uid.to_string()), folder, Mode::empty())?;
    let ours = openat(&runtime, "andromeda-proxy", folder, Mode::empty())?;
    // Without waiting for a writer, should it be a pipe.
    let flags = OFlag::O_RDONLY | OFlag::O_NOFOLLOW | OFlag::O_NONBLOCK | OFlag::O_CLOEXEC;
    Ok(File::from(openat(&ours, name, flags, Mode::empty())?))
}

fn address(port: u16) -> String {
    format!("http://127.0.0.1:{port}")
}

/// The content of the `PORTS` file that names `ports`.
#[must_use]
pub fn ports_file(ports: &[u16]) -> String {
    ports.iter().map(|&port| address(port) + "\n").collect()
}

/// The ports that a `PORTS` file names; `None` when a line is not exactly an address of a relay.
#[must_use]
pub fn ports(content: &[u8]) -> Option<Vec<u16>> {
    content.split_inclusive(|&byte| byte == b'\n').map(port_of).collect()
}

/// Exactly `http://127.0.0.1:<port>`, with at most an ending newline.
fn port_of(content: &[u8]) -> Option<u16> {
    let line = content.strip_suffix(b"\n").unwrap_or(content);
    let digits = std::str::from_utf8(line.strip_prefix(b"http://127.0.0.1:")?).ok()?;
    let plain = !digits.starts_with('0') && digits.bytes().all(|b| b.is_ascii_digit());
    plain.then(|| digits.parse().ok()).flatten()
}

#[cfg(test)]
#[allow(clippy::unwrap_used)]
mod tests {
    use std::fs;
    use std::os::unix::fs::symlink;
    use std::path::PathBuf;

    use super::*;

    fn me() -> u32 {
        nix::unistd::getuid().as_raw()
    }

    /// A folder like /run/user with `content` as the address of the folder `uid`; the file is this user's.
    fn run_folder(uid: u32, content: &[u8]) -> (tempfile::TempDir, PathBuf) {
        let run = tempfile::tempdir().unwrap();
        let folder = run.path().join(uid.to_string()).join("andromeda-proxy");
        fs::create_dir_all(&folder).unwrap();
        fs::write(folder.join("address"), content).unwrap();
        (run, folder.join("address"))
    }

    fn found(run: &tempfile::TempDir, uid: u32) -> Option<String> {
        Relay::find(run.path(), uid, |_| None).map(|relay| relay.url())
    }

    #[test]
    fn the_address_the_relay_writes_is_read() {
        for content in [&b"http://127.0.0.1:3128\n"[..], b"http://127.0.0.1:3128"] {
            let (run, _) = run_folder(me(), content);
            assert_eq!(found(&run, me()).as_deref(), Some("http://127.0.0.1:3128"));
        }
    }

    #[test]
    fn anything_but_exactly_that_address_is_no_relay() {
        let huge = [b"http://127.0.0.1:3128\n".to_vec(), vec![b'a'; 1 << 20]].concat();
        for content in [
            &b""[..],
            b"junk",
            b"http://127.0.0.2:3128\n",
            b"http://localhost:3128\n",
            b"http://evil.example:3128\n",
            b"https://127.0.0.1:3128\n",
            b"http://user@127.0.0.1:3128\n",
            b"http://127.0.0.1:3128/\n",
            b"http://127.0.0.1:3128\n\n",
            b"http://127.0.0.1:3128 \n",
            b"http://127.0.0.1:0\n",
            b"http://127.0.0.1:03128\n",
            b"http://127.0.0.1:+3128\n",
            b"http://127.0.0.1:65536\n",
            b"http://127.0.0.1:\n",
            &huge,
        ] {
            let (run, _) = run_folder(me(), content);
            assert_eq!(found(&run, me()), None, "{:?}", String::from_utf8_lossy(&content[..content.len().min(40)]));
        }
    }

    #[test]
    fn a_file_of_another_owner_is_no_relay() {
        let other = me() + 1;
        let (run, _) = run_folder(other, b"http://127.0.0.1:3128\n");
        assert_eq!(found(&run, other), None);
    }

    #[test]
    fn a_link_on_the_way_is_not_followed() {
        let (run, file) = run_folder(me(), b"http://127.0.0.1:3128\n");
        let real = run.path().join("real");
        fs::rename(&file, &real).unwrap();
        symlink(&real, &file).unwrap();
        assert_eq!(found(&run, me()), None, "the file");

        let (run, file) = run_folder(me(), b"http://127.0.0.1:3128\n");
        let folder = file.parent().unwrap();
        let elsewhere = run.path().join("elsewhere");
        fs::rename(folder, &elsewhere).unwrap();
        symlink(&elsewhere, folder).unwrap();
        assert_eq!(found(&run, me()), None, "its folder");
    }

    #[test]
    fn a_pipe_or_a_folder_in_its_place_is_no_relay_and_nothing_waits() {
        let (run, file) = run_folder(me(), b"");
        fs::remove_file(&file).unwrap();
        nix::unistd::mkfifo(&file, Mode::S_IRUSR | Mode::S_IWUSR).unwrap();
        assert_eq!(found(&run, me()), None);
        fs::remove_file(&file).unwrap();
        fs::create_dir(&file).unwrap();
        assert_eq!(found(&run, me()), None);
        fs::remove_dir(&file).unwrap();
        assert_eq!(found(&run, me()), None);
    }

    #[test]
    fn another_proxy_in_the_environment_wins() {
        let (run, _) = run_folder(me(), b"http://127.0.0.1:3128\n");
        let with = |name: &'static str, value: &'static str| {
            Relay::find(run.path(), me(), move |asked| (asked == name).then(|| value.into()))
        };
        for name in PROXY_VARS {
            assert_eq!(with(name, "http://proxy.example:8080"), None, "{name}");
            assert_eq!(with(name, "http://127.0.0.1:8080"), None, "{name}: a proxy of the person's own");
            assert!(with(name, "http://127.0.0.1:3128").is_some(), "{name}: the relay itself");
            assert!(with(name, "").is_some(), "{name}: empty reads as unset");
        }
    }

    #[test]
    fn an_address_the_relay_had_is_not_another_proxy() {
        let (run, file) = run_folder(me(), b"http://127.0.0.1:3130\n");
        let had = file.with_file_name(PORTS);
        fs::write(&had, ports_file(&[3128, 3129, 3130])).unwrap();
        let with = |set: &'static [(&str, &str)]| {
            let env = move |asked: &str| set.iter().find(|(name, _)| *name == asked).map(|(_, value)| value.into());
            Relay::find(run.path(), me(), env)
        };
        // The child of a process that started before the relay moved, twice even, gets where it is now.
        let relay = with(&[("http_proxy", "http://127.0.0.1:3128"), ("all_proxy", "http://127.0.0.1:3129")]).unwrap();
        assert_eq!(relay.url(), "http://127.0.0.1:3130");
        assert!(relay.variables().contains(&("http_proxy", "http://127.0.0.1:3130".to_owned())));
        // A proxy of the person's own on this computer is one, also beside an old address.
        assert_eq!(with(&[("http_proxy", "http://127.0.0.1:3131")]), None);
        assert_eq!(with(&[("http_proxy", "http://127.0.0.1:3128"), ("https_proxy", "http://127.0.0.1:3131")]), None);
        for value in ["http://localhost:3128", "http://127.0.0.1:3128/", "http://me@127.0.0.1:3128"] {
            let env = |name: &str| (name == "http_proxy").then(|| value.into());
            assert_eq!(Relay::find(run.path(), me(), env), None, "{value}");
        }
    }

    #[test]
    fn a_list_of_former_addresses_that_cannot_be_read_names_none() {
        let old = |name: &str| (name == "http_proxy").then(|| "http://127.0.0.1:3128".into());
        let (run, file) = run_folder(me(), b"http://127.0.0.1:3130\n");
        let had = file.with_file_name(PORTS);
        let found = || Relay::find(run.path(), me(), old);
        assert_eq!(found(), None, "no list");
        for content in [&b"http://127.0.0.1:3128\nhttp://proxy.example:1\n"[..], &[b'\n'; 2048]] {
            fs::write(&had, content).unwrap();
            assert_eq!(found(), None);
        }
        let real = run.path().join("real");
        fs::write(&real, ports_file(&[3128])).unwrap();
        fs::remove_file(&had).unwrap();
        symlink(&real, &had).unwrap();
        assert_eq!(found(), None, "a link");
        fs::remove_file(&had).unwrap();
        fs::rename(&real, &had).unwrap();
        assert!(found().is_some());
    }

    #[test]
    fn a_child_gets_the_relay_and_keeps_a_set_list_of_direct_hosts() {
        let (run, _) = run_folder(me(), b"http://127.0.0.1:3128\n");
        let relay = Relay::find(run.path(), me(), |_| None).unwrap();
        let variables = relay.variables();
        let names: Vec<&str> = variables.iter().map(|(name, _)| *name).collect();
        assert_eq!(names, [&PROXY_VARS[..], &DIRECT_VARS[..]].concat());
        for (name, value) in &variables {
            let wanted = if DIRECT_VARS.contains(name) { OWN } else { "http://127.0.0.1:3128" };
            assert_eq!(value, wanted, "{name}");
        }
        let relay = Relay::find(run.path(), me(), |name| (name == "no_proxy").then(|| "intranet".into())).unwrap();
        let names: Vec<&str> = relay.variables().iter().map(|(name, _)| *name).collect();
        assert!(names.contains(&"NO_PROXY") && !names.contains(&"no_proxy"), "{names:?}");
    }

    #[cfg(feature = "peer")]
    #[test]
    fn the_listener_of_the_address_must_be_the_relays_person() {
        let listener = std::net::TcpListener::bind("127.0.0.1:0").unwrap();
        let port = listener.local_addr().unwrap().port();
        let of = |uid| Relay { port, uid, direct: [None, None] };
        of(me()).listening().unwrap();
        let other = of(me() + 1).listening().unwrap_err();
        assert_eq!(other.kind(), io::ErrorKind::PermissionDenied, "{other}");
        let (_held, port) = dead();
        let gone = Relay { port, uid: me(), direct: [None, None] }.listening().unwrap_err();
        assert_eq!(gone.kind(), io::ErrorKind::ConnectionRefused, "{gone}");
    }

    /// A port that refuses, held so that nothing else gets it.
    #[cfg(any(feature = "ureq", feature = "peer"))]
    fn dead() -> (std::os::fd::OwnedFd, u16) {
        use std::os::fd::AsRawFd as _;

        use nix::sys::socket::{AddressFamily, SockFlag, SockType, SockaddrIn, bind, getsockname, socket};

        let held = socket(AddressFamily::Inet, SockType::Stream, SockFlag::SOCK_CLOEXEC, None).unwrap();
        bind(held.as_raw_fd(), &SockaddrIn::new(127, 0, 0, 1, 0)).unwrap();
        let port = getsockname::<SockaddrIn>(held.as_raw_fd()).unwrap().port();
        (held, port)
    }

    #[cfg(feature = "ureq")]
    mod requests {
        use std::io::{BufRead, BufReader, Write as _};
        use std::net::{SocketAddr, TcpListener};
        use std::sync::mpsc;
        use std::time::Duration;

        use super::*;

        /// The first line of a request, once its head has been read.
        fn first_line(reader: &mut impl BufRead) -> String {
            let mut first = String::new();
            reader.read_line(&mut first).unwrap();
            let mut line = String::new();
            while reader.read_line(&mut line).unwrap() > 2 {
                line.clear();
            }
            first.trim_end().to_owned()
        }

        /// A proxy as many are: it tunnels to port 443 only, and nothing here is https, so every tunnel is refused.
        /// Answers every other request with 200 and tells its first line.
        fn server(address: &str) -> (SocketAddr, mpsc::Receiver<String>) {
            let listener = TcpListener::bind((address, 0)).unwrap();
            let at = listener.local_addr().unwrap();
            let (send, lines) = mpsc::channel();
            std::thread::spawn(move || {
                for mut stream in listener.incoming().map_while(Result::ok) {
                    let mut reader = BufReader::new(stream.try_clone().unwrap());
                    let first = first_line(&mut reader);
                    let answer: &[u8] = if first.starts_with("CONNECT ") {
                        b"HTTP/1.1 403 Forbidden\r\nContent-Length: 0\r\n\r\n"
                    } else {
                        b"HTTP/1.1 200 OK\r\nContent-Length: 2\r\nConnection: close\r\n\r\nok"
                    };
                    stream.write_all(answer).unwrap();
                    if send.send(first).is_err() {
                        return;
                    }
                }
            });
            (at, lines)
        }

        fn relay(port: u16) -> Relay {
            let (run, _) = run_folder(me(), format!("http://127.0.0.1:{port}\n").as_bytes());
            Relay::find(run.path(), me(), |_| None).unwrap()
        }

        fn get(relay: &Relay, url: &str) -> Result<String, ureq::Error> {
            let agent: ureq::Agent = crate::web::config().timeout_global(Some(Duration::from_secs(10))).build().into();
            through(Some(relay), agent.get(url))?.call()?.body_mut().read_to_string()
        }

        #[test]
        fn a_request_goes_to_the_relay_and_one_for_this_computer_does_not() {
            let (at, seen) = server("127.0.0.1");
            let (origin, direct) = server("127.0.0.1");
            let relay = relay(at.port());
            assert_eq!(get(&relay, "http://site.invalid/file").unwrap(), "ok");
            let asked = seen.recv().unwrap();
            assert_eq!(asked, "GET http://site.invalid/file HTTP/1.1", "plain http is forwarded, not tunnelled");
            assert_eq!(get(&relay, &format!("http://{origin}/here")).unwrap(), "ok");
            assert_eq!(direct.recv().unwrap(), "GET /here HTTP/1.1");
        }

        #[test]
        fn a_relay_that_does_not_answer_is_an_error_and_nothing_goes_direct() {
            let (_held, port) = dead();
            // Loopback too, but not one of the addresses that go direct.
            let (origin, direct) = server("127.0.0.2");
            assert!(get(&relay(port), &format!("http://{origin}/file")).is_err());
            assert!(direct.try_recv().is_err());
        }

        #[cfg(feature = "peer")]
        fn checked(relay: &Relay, url: &str) -> Result<String, ureq::Error> {
            let config = crate::web::config().timeout_global(Some(Duration::from_secs(10)));
            crate::web::checked(config, relay)?.get(url).call()?.body_mut().read_to_string()
        }

        #[cfg(feature = "peer")]
        #[test]
        fn a_checked_agent_uses_the_persons_relay_and_still_goes_direct_to_this_computer() {
            let (at, seen) = server("127.0.0.1");
            let (origin, direct) = server("127.0.0.1");
            let relay = relay(at.port());
            assert_eq!(checked(&relay, "http://site.invalid/file").unwrap(), "ok");
            assert_eq!(seen.recv().unwrap(), "GET http://site.invalid/file HTTP/1.1");
            assert_eq!(checked(&relay, &format!("http://{origin}/here")).unwrap(), "ok");
            assert_eq!(direct.recv().unwrap(), "GET /here HTTP/1.1");
        }

        #[cfg(feature = "peer")]
        #[test]
        fn a_checked_agent_tunnels_https_through_the_persons_relay() {
            let listener = TcpListener::bind("127.0.0.1:0").unwrap();
            let relay = relay(listener.local_addr().unwrap().port());
            let proxy = std::thread::spawn(move || {
                let mut stream = listener.accept().unwrap().0;
                let mut reader = BufReader::new(stream.try_clone().unwrap());
                let asked = first_line(&mut reader);
                stream.write_all(b"HTTP/1.1 200 Connection established\r\n\r\n").unwrap();
                (asked, reader.fill_buf().unwrap().first().copied())
            });
            assert!(checked(&relay, "https://site.invalid/file").is_err());
            // A TLS handshake record comes through the tunnel.
            assert_eq!(proxy.join().unwrap(), ("CONNECT site.invalid:443 HTTP/1.1".to_owned(), Some(22)));
        }

        #[cfg(feature = "peer")]
        #[test]
        fn a_checked_agent_sends_nothing_to_another_users_listener() {
            let listener = TcpListener::bind("127.0.0.1:0").unwrap();
            let relay = Relay { port: listener.local_addr().unwrap().port(), uid: me() + 1, direct: [None, None] };
            for url in ["http://site.invalid/file", "https://site.invalid/file"] {
                let failed = checked(&relay, url).unwrap_err().to_string();
                assert!(failed.contains("another user's program listens"), "{failed}");
                let mut sent = Vec::new();
                listener.accept().unwrap().0.read_to_end(&mut sent).unwrap();
                assert_eq!(String::from_utf8_lossy(&sent), "", "{url}");
            }
        }

        #[cfg(feature = "peer")]
        #[test]
        fn a_checked_agent_fails_when_nothing_listens_and_nothing_goes_direct() {
            let (_held, port) = dead();
            let (origin, direct) = server("127.0.0.2");
            assert!(checked(&relay(port), &format!("http://{origin}/file")).is_err());
            assert!(direct.try_recv().is_err());
        }
    }
}
