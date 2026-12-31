//! A hub and its relay on loopback, a keyring in memory, and fake servers and proxies.

#![allow(clippy::unwrap_used, clippy::expect_used, dead_code)]

use std::collections::HashMap;
use std::net::{Ipv4Addr, SocketAddr};
use std::sync::atomic::{AtomicBool, AtomicUsize, Ordering};
use std::sync::{Arc, Mutex};
use std::time::Duration;

use andromeda_proxy::dial::{Dialer, Resolve, Timeouts};
use andromeda_proxy::hub::{Config, Fields, Hub, Listed};
use andromeda_proxy::keyring::{Lookup, Secret, Secrets};
use andromeda_proxy::list::Kind;
use andromeda_proxy::relay::{Owner, Relay};
use andromeda_proxy::state::State;
use andromeda_proxy::{list, peer};
use futures_util::FutureExt as _;
use futures_util::future::BoxFuture;
use rustls::pki_types::{CertificateDer, PrivateKeyDer};
use tokio::io::{AsyncBufReadExt, AsyncRead, AsyncReadExt, AsyncWrite, AsyncWriteExt, BufReader};
use tokio::net::{TcpListener, TcpSocket, TcpStream};
use tokio::sync::mpsc;

/// Resolves to 127.0.0.1 and is not read as this computer by the route rules, so only a route that goes direct
/// reaches a local server by it.
pub const DIRECTLY: &str = "127.1";

/// The password every test must not find in a file, a reply or a log.
pub const PASSWORD: &str = "s3cret-Hunter2";

/// The `Proxy-Authorization` of `user` with the password.
pub fn basic(user: &str) -> String {
    use base64::Engine as _;
    format!("Basic {}", base64::engine::general_purpose::STANDARD.encode(format!("{user}:{PASSWORD}")))
}

#[derive(Clone, Default)]
pub struct Memory {
    pub items: Arc<Mutex<HashMap<String, String>>>,
    pub locked: Arc<AtomicBool>,
    /// Every store and erase asked of it.
    pub writes: Arc<AtomicUsize>,
}

impl Secrets for Memory {
    fn lookup<'a>(&'a self, id: &'a str) -> BoxFuture<'a, Result<Lookup, String>> {
        let item = self.items.lock().unwrap().get(id).cloned();
        let found = match (self.locked.load(Ordering::Relaxed), item) {
            (false, Some(password)) => Lookup::Found(Secret::new(password)),
            (false, None) => Lookup::Missing,
            (true, Some(_)) => Lookup::Locked,
            (true, None) => Lookup::Unknown,
        };
        async move { Ok(found) }.boxed()
    }

    fn store<'a>(&'a self, id: &'a str, _: &'a str, password: &'a Secret) -> BoxFuture<'a, Result<(), String>> {
        self.writes.fetch_add(1, Ordering::SeqCst);
        self.items.lock().unwrap().insert(id.into(), password.reveal().into());
        async { Ok(()) }.boxed()
    }

    fn erase<'a>(&'a self, id: &'a str) -> BoxFuture<'a, Result<(), String>> {
        self.writes.fetch_add(1, Ordering::SeqCst);
        self.items.lock().unwrap().remove(id);
        async { Ok(()) }.boxed()
    }
}

pub struct World {
    pub hub: Arc<Hub>,
    pub secrets: Memory,
    pub dir: tempfile::TempDir,
    pub port: u16,
}

pub struct Options {
    pub owner: Owner,
    pub roots: Vec<CertificateDer<'static>>,
    pub script_limit: Duration,
    pub resolve: Option<Resolve>,
}

impl Default for Options {
    fn default() -> Self {
        Self { owner: Arc::new(peer::owner), roots: Vec::new(), script_limit: Duration::from_secs(3), resolve: None }
    }
}

/// Moves the clock on without the wait.
pub async fn pass(seconds: u64) {
    tokio::time::pause();
    tokio::time::advance(Duration::from_secs(seconds)).await;
    tokio::time::resume();
    tokio::task::yield_now().await;
}

pub fn own_uid() -> u32 {
    rustix::process::getuid().as_raw()
}

pub fn hub(dir: &std::path::Path, secrets: Memory, port: u16, options: &Options) -> Arc<Hub> {
    let timeouts = Timeouts { connect: Duration::from_secs(2), reply: Duration::from_secs(2) };
    let mut dialer = Dialer::new(&options.roots, timeouts, port).unwrap();
    if let Some(resolve) = &options.resolve {
        dialer = dialer.resolving(resolve.clone());
    }
    let config = Config {
        dir: dir.into(),
        helper: env!("CARGO_BIN_EXE_andromeda-proxy").into(),
        script_limit: options.script_limit,
        roots: options.roots.clone(),
        dialer,
    };
    let loaded = list::load(dir).unwrap();
    Hub::new(config, Box::new(secrets), loaded.entries, loaded.problem)
}

pub async fn world_with(options: Options) -> World {
    let listener = TcpListener::bind((Ipv4Addr::LOCALHOST, 0)).await.unwrap();
    let port = listener.local_addr().unwrap().port();
    let dir = tempfile::tempdir().unwrap();
    let secrets = Memory::default();
    let hub = hub(dir.path(), secrets.clone(), port, &options);
    tokio::spawn(Relay::new(hub.clone(), options.owner, own_uid()).serve(listener));
    World { hub, secrets, dir, port }
}

pub async fn world() -> World {
    world_with(Options::default()).await
}

pub fn fields(address: &str, kind: Option<Kind>, networks: &[&str]) -> Fields {
    Fields {
        name: Some("Office".into()),
        address: Some(Secret::new(address.into())),
        kind,
        networks: Some(networks.iter().map(|&n| n.to_owned()).collect()),
        ..Fields::default()
    }
}

impl World {
    pub async fn add(&self, address: &str, kind: Option<Kind>, networks: &[&str]) -> String {
        self.hub.add(fields(address, kind, networks)).await.unwrap()
    }

    fn listed(&self, id: &str) -> Listed {
        self.hub.proxies().into_iter().find(|proxy| proxy.entry.id == id).unwrap()
    }

    pub fn state(&self, id: &str) -> State {
        self.listed(id).state
    }

    pub fn asks(&self, id: &str) -> Option<String> {
        self.listed(id).asks
    }

    pub fn signs_in(&self, id: &str) -> Vec<String> {
        self.listed(id).entry.signs_in
    }

    /// What the page shows as the one to get a password.
    pub fn shown(&self, id: &str) -> String {
        let listed = self.listed(id);
        match listed.entry.kind {
            Kind::Setup => listed.asks.unwrap_or_default(),
            Kind::Http | Kind::Https | Kind::Socks5 | Kind::Direct => listed.entry.address,
        }
    }

    /// As the page saves one: with what it shows.
    pub async fn save_password(&self, id: &str, user: &str, password: &str) {
        self.hub.set_password(id, user, Secret::new(password.into()), &self.shown(id)).await.unwrap();
    }

    pub async fn set_password(&self, id: &str, user: &str) {
        self.save_password(id, user, PASSWORD).await;
    }

    pub async fn take_password(&self, id: &str) {
        self.hub.set_password(id, "", Secret::default(), "").await.unwrap();
    }

    pub async fn connect(&self) -> BufReader<TcpStream> {
        BufReader::new(TcpStream::connect((Ipv4Addr::LOCALHOST, self.port)).await.unwrap())
    }

    /// Sends `request` on a connection of its own and returns all that comes back.
    pub async fn send(&self, request: &str) -> String {
        let mut client = self.connect().await;
        client.write_all(request.as_bytes()).await.unwrap();
        rest(&mut client).await
    }

    pub async fn get(&self, url: &str) -> String {
        self.send(&format!("GET {url} HTTP/1.1\r\nHost: ignored\r\nConnection: close\r\n\r\n")).await
    }

    /// A CONNECT and the head of its answer.
    pub async fn tunnel(&self, target: &str) -> (BufReader<TcpStream>, String) {
        let mut client = self.connect().await;
        client.write_all(format!("CONNECT {target} HTTP/1.1\r\nHost: {target}\r\n\r\n").as_bytes()).await.unwrap();
        let head = head(&mut client).await;
        (client, head)
    }
}

/// Everything until the other side is done; a test fails rather than hangs.
pub async fn rest<R: AsyncRead + Unpin>(from: &mut R) -> String {
    let mut all = Vec::new();
    let read = from.read_to_end(&mut all);
    // A reset after the answer is as good as its end.
    if let Err(e) = tokio::time::timeout(Duration::from_secs(10), read).await.expect("the answer never ended") {
        assert_eq!(e.kind(), std::io::ErrorKind::ConnectionReset);
    }
    String::from_utf8_lossy(&all).into_owned()
}

/// The lines up to the empty one; empty when the stream ended.
pub async fn head<R: tokio::io::AsyncBufRead + Unpin>(from: &mut R) -> String {
    let mut head = String::new();
    loop {
        let mut line = String::new();
        let read = tokio::time::timeout(Duration::from_secs(10), from.read_line(&mut line)).await.unwrap();
        if read.unwrap_or(0) == 0 {
            return head;
        }
        let end = line == "\r\n";
        head.push_str(&line);
        if end {
            return head;
        }
    }
}

pub fn content_length(head: &str) -> usize {
    head.lines()
        .find_map(|line| line.to_ascii_lowercase().strip_prefix("content-length:").map(|v| v.trim().parse().unwrap()))
        .unwrap_or(0)
}

/// One response with a length, from a connection that stays open.
pub async fn response(from: &mut BufReader<TcpStream>) -> (String, String) {
    let head = head(from).await;
    let mut body = vec![0; content_length(&head)];
    from.read_exact(&mut body).await.unwrap();
    (head, String::from_utf8(body).unwrap())
}

#[derive(Clone)]
pub struct Fake {
    pub address: SocketAddr,
    /// Request heads, or the targets a SOCKS proxy was asked for.
    pub seen: Arc<Mutex<Vec<String>>>,
    pub connections: Arc<AtomicUsize>,
}

impl Fake {
    pub fn connections(&self) -> usize {
        self.connections.load(Ordering::SeqCst)
    }

    pub fn seen(&self) -> String {
        self.seen.lock().unwrap().join("")
    }

    pub fn at(&self) -> String {
        self.address.to_string()
    }

    /// As `signs_in` and `asks` name it.
    pub fn http(&self) -> String {
        format!("http://{}", self.address)
    }
}

async fn serve<F, Fut>(handle: F) -> Fake
where
    F: Fn(TcpStream, Arc<Mutex<Vec<String>>>) -> Fut + Send + 'static,
    Fut: Future<Output = ()> + Send + 'static,
{
    serve_on(TcpListener::bind((Ipv4Addr::LOCALHOST, 0)).await.unwrap(), handle)
}

fn serve_on<F, Fut>(listener: TcpListener, handle: F) -> Fake
where
    F: Fn(TcpStream, Arc<Mutex<Vec<String>>>) -> Fut + Send + 'static,
    Fut: Future<Output = ()> + Send + 'static,
{
    let fake = Fake { address: listener.local_addr().unwrap(), seen: Arc::default(), connections: Arc::default() };
    let (seen, connections) = (fake.seen.clone(), fake.connections.clone());
    tokio::spawn(async move {
        while let Ok((stream, _)) = listener.accept().await {
            connections.fetch_add(1, Ordering::SeqCst);
            tokio::spawn(handle(stream, seen.clone()));
        }
    });
    fake
}

/// A port that refuses, held so that no other test's server gets it.
pub struct Dead(TcpSocket);

impl std::fmt::Display for Dead {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        self.0.local_addr().unwrap().fmt(f)
    }
}

pub fn dead() -> Dead {
    let socket = TcpSocket::new_v4().unwrap();
    socket.bind((Ipv4Addr::LOCALHOST, 0).into()).unwrap();
    Dead(socket)
}

fn answer(body: &str) -> String {
    format!("HTTP/1.1 200 OK\r\nContent-Length: {}\r\n\r\n{body}", body.len())
}

/// A web server: answers each request with `name` and the body it got.
pub async fn origin(name: &'static str) -> Fake {
    serve(move |stream, seen| async move {
        let mut stream = BufReader::new(stream);
        loop {
            let request = head(&mut stream).await;
            if request.is_empty() {
                return;
            }
            let mut body = vec![0; content_length(&request)];
            stream.read_exact(&mut body).await.unwrap();
            seen.lock().unwrap().push(request);
            let body = format!("{name}{}", String::from_utf8_lossy(&body));
            if stream.write_all(answer(&body).as_bytes()).await.is_err() {
                return;
            }
        }
    })
    .await
}

/// Reads until the other side stops sending, then says what it got: a half close passed both ways.
async fn echo<S: AsyncRead + AsyncWrite + Unpin>(mut stream: S) {
    let mut got = Vec::new();
    stream.read_to_end(&mut got).await.unwrap();
    stream.write_all(&[b"got:".as_slice(), &got].concat()).await.unwrap();
    stream.shutdown().await.unwrap();
}

async fn http_proxy_on<S>(
    stream: S,
    seen: Arc<Mutex<Vec<String>>>,
    name: &'static str,
    wants: Option<(&'static str, String)>,
) where
    S: AsyncRead + AsyncWrite + Unpin,
{
    let mut stream = BufReader::new(stream);
    loop {
        let request = head(&mut stream).await;
        if request.is_empty() {
            return;
        }
        seen.lock().unwrap().push(request.clone());
        let mut body = vec![0; content_length(&request)];
        stream.read_exact(&mut body).await.unwrap();
        if let Some((scheme, value)) = &wants
            && !request.contains(&format!("Proxy-Authorization: {value}\r\n"))
        {
            let refusal = format!(
                "HTTP/1.1 407 Proxy Authentication Required\r\nProxy-Authenticate: {scheme}\r\nContent-Length: 0\r\n\r\n"
            );
            stream.write_all(refusal.as_bytes()).await.unwrap();
            continue;
        }
        if request.starts_with("CONNECT ") {
            stream.write_all(b"HTTP/1.1 200 Connection established\r\n\r\n").await.unwrap();
            return echo(stream).await;
        }
        if stream.write_all(answer(name).as_bytes()).await.is_err() {
            return;
        }
    }
}

pub async fn http_proxy(name: &'static str) -> Fake {
    serve(move |stream, seen| http_proxy_on(stream, seen, name, None)).await
}

/// One that begins to answer where nothing did.
pub fn http_proxy_at(dead: Dead, name: &'static str) -> Fake {
    serve_on(dead.0.listen(16).unwrap(), move |stream, seen| http_proxy_on(stream, seen, name, None))
}

/// A server that reads a request's head and leaves the rest of the connection to the test.
pub async fn held_server() -> (Fake, mpsc::UnboundedReceiver<BufReader<TcpStream>>) {
    let (held, requests) = mpsc::unbounded_channel();
    let fake = serve(move |stream, seen| {
        let held = held.clone();
        async move {
            let mut stream = BufReader::new(stream);
            let request = head(&mut stream).await;
            seen.lock().unwrap().push(request);
            held.send(stream).unwrap();
        }
    })
    .await;
    (fake, requests)
}

/// Switches protocols, sends `first` along with the head, then says what it got.
pub async fn upgrader(first: &'static str) -> Fake {
    serve(move |stream, seen| async move {
        let mut stream = BufReader::new(stream);
        let request = head(&mut stream).await;
        seen.lock().unwrap().push(request);
        let answer = format!("HTTP/1.1 101 Switching Protocols\r\nConnection: Upgrade\r\nUpgrade: x\r\n\r\n{first}");
        stream.write_all(answer.as_bytes()).await.unwrap();
        echo(stream).await;
    })
    .await
}

/// An address that takes no connection and says nothing: a listener whose queue of one is full. It hangs as long as
/// the two returned are kept.
pub async fn hanging_address() -> (TcpListener, TcpStream, SocketAddr) {
    let socket = tokio::net::TcpSocket::new_v4().unwrap();
    socket.bind((Ipv4Addr::LOCALHOST, 0).into()).unwrap();
    let listener = socket.listen(0).unwrap();
    let address = listener.local_addr().unwrap();
    let filler = TcpStream::connect(address).await.unwrap();
    let next = tokio::time::timeout(Duration::from_millis(300), TcpStream::connect(address)).await;
    assert!(next.is_err(), "the address answers");
    (listener, filler, address)
}

/// `wants`: the scheme it offers and the `Proxy-Authorization` it takes.
pub async fn guarded_proxy(scheme: &'static str, value: String) -> Fake {
    serve(move |stream, seen| http_proxy_on(stream, seen, "guarded", Some((scheme, value.clone())))).await
}

/// TLS for 127.0.0.1, and the certificate to trust it by.
fn tls() -> (tokio_rustls::TlsAcceptor, CertificateDer<'static>) {
    let signed = rcgen::generate_simple_self_signed(vec!["127.0.0.1".to_owned()]).unwrap();
    let certificate = signed.cert.der().clone();
    let key = PrivateKeyDer::Pkcs8(signed.signing_key.serialize_der().into());
    let provider = Arc::new(rustls::crypto::ring::default_provider());
    let config = rustls::ServerConfig::builder_with_provider(provider)
        .with_safe_default_protocol_versions()
        .unwrap()
        .with_no_client_auth()
        .with_single_cert(vec![certificate.clone()], key)
        .unwrap();
    (tokio_rustls::TlsAcceptor::from(Arc::new(config)), certificate)
}

/// A proxy behind a sign-in that answers over TLS and in the clear on one port, and the certificate for the first.
pub async fn either_way_proxy(value: String) -> (Fake, CertificateDer<'static>) {
    let (acceptor, certificate) = tls();
    let fake = serve(move |stream, seen| {
        let (acceptor, wants) = (acceptor.clone(), Some(("Basic", value.clone())));
        async move {
            let mut first = [0];
            if stream.peek(&mut first).await.unwrap_or(0) == 0 {
                return;
            }
            // A TLS connection opens with a handshake record.
            if first != [0x16] {
                return http_proxy_on(stream, seen, "in the clear", wants).await;
            }
            if let Ok(stream) = acceptor.accept(stream).await {
                http_proxy_on(stream, seen, "over tls", wants).await;
            }
        }
    })
    .await;
    (fake, certificate)
}

/// An `https://` proxy at 127.0.0.1, and the certificate to trust it by.
pub async fn tls_proxy(name: &'static str) -> (Fake, CertificateDer<'static>) {
    let (acceptor, certificate) = tls();
    let fake = serve(move |stream, seen| {
        let acceptor = acceptor.clone();
        async move {
            if let Ok(stream) = acceptor.accept(stream).await {
                http_proxy_on(stream, seen, name, None).await;
            }
        }
    })
    .await;
    (fake, certificate)
}

pub async fn socks_proxy(sign_in: Option<(&'static str, &'static str)>) -> Fake {
    socks(sign_in, false).await
}

/// A SOCKS5 proxy behind which a web server answers, keeping the request heads it got.
pub async fn socks_web_proxy(sign_in: Option<(&'static str, &'static str)>) -> Fake {
    socks(sign_in, true).await
}

async fn socks(sign_in: Option<(&'static str, &'static str)>, web: bool) -> Fake {
    serve(move |mut stream, seen| async move {
        let mut greeting = [0; 2];
        if stream.read_exact(&mut greeting).await.is_err() {
            return;
        }
        let mut methods = vec![0; usize::from(greeting[1])];
        stream.read_exact(&mut methods).await.unwrap();
        let chosen = if sign_in.is_some() { 2 } else { 0 };
        if !methods.contains(&chosen) {
            stream.write_all(&[5, 0xff]).await.unwrap();
            return;
        }
        stream.write_all(&[5, chosen]).await.unwrap();
        if let Some((user, password)) = sign_in {
            assert_eq!(stream.read_u8().await.unwrap(), 1);
            let mut given = Vec::new();
            for _ in 0..2 {
                let length = stream.read_u8().await.unwrap();
                let mut bytes = vec![0; usize::from(length)];
                stream.read_exact(&mut bytes).await.unwrap();
                given.push(String::from_utf8(bytes).unwrap());
            }
            let ok = given == [user, password];
            stream.write_all(&[1, u8::from(!ok)]).await.unwrap();
            if !ok {
                return;
            }
        }
        let mut request = [0; 4];
        stream.read_exact(&mut request).await.unwrap();
        let host = match request[3] {
            1 => {
                let mut ip = [0; 4];
                stream.read_exact(&mut ip).await.unwrap();
                Ipv4Addr::from(ip).to_string()
            }
            3 => {
                let mut name = vec![0; usize::from(stream.read_u8().await.unwrap())];
                stream.read_exact(&mut name).await.unwrap();
                format!("name:{}", String::from_utf8(name).unwrap())
            }
            kind => panic!("address type {kind}"),
        };
        let port = stream.read_u16().await.unwrap();
        seen.lock().unwrap().push(format!("{host}:{port}\n"));
        stream.write_all(&[5, 0, 0, 1, 0, 0, 0, 0, 0, 0]).await.unwrap();
        if web {
            let request = head(&mut BufReader::new(&mut stream)).await;
            seen.lock().unwrap().push(request);
            stream.write_all(answer("web").as_bytes()).await.unwrap();
            return;
        }
        echo(stream).await;
    })
    .await
}
