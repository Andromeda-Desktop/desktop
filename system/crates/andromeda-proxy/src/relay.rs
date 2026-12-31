//! The listener apps talk to. Each request takes the route the hub plans for it at that moment.

use std::io;
use std::net::SocketAddr;
use std::sync::Arc;
use std::sync::atomic::{AtomicUsize, Ordering};
use std::time::Duration;

use andromeda_rt::backoff::Backoff;
use andromeda_rt::ipc::ClientSlots;
use futures_util::FutureExt as _;
use tokio::io::{AsyncBufRead, AsyncBufReadExt as _, AsyncWrite, AsyncWriteExt as _, BufReader};
use tokio::net::tcp::{OwnedReadHalf, OwnedWriteHalf};
use tokio::net::{TcpListener, TcpStream};
use tokio::time::{sleep, timeout};

use crate::dial::{Demand, Failure, Login, Stream, sign_in};
use crate::http::{self, Body, Cut, HeadError, Request, Response};
use crate::hub::{Hub, Plan, Ticket};
use crate::route::{Choice, HostPort, host_name};
use crate::state::Reason;

/// How long another user's connection is answered, and how many at once; one more is closed without a word.
const REFUSAL: Duration = Duration::from_secs(1);
const REFUSALS: usize = 8;
/// The request head, also while a kept connection waits for its next one.
const HEAD_TIMEOUT: Duration = Duration::from_secs(30);
/// Each connection holds two descriptors; the service's unit allows 4096.
pub const CONNECTIONS: usize = 1024;
/// How often a request that waits for its answer looks whether its client is still there.
const LEFT_CHECK: Duration = Duration::from_secs(1);
/// How long what a client sent before it left may take to reach the server.
const LAST_UPLOAD: Duration = Duration::from_secs(10);
/// How long a close waits for a client that sends nothing more, and for one that goes on sending.
const QUIET: Duration = Duration::from_secs(1);
const DRAIN: Duration = Duration::from_secs(30);

/// The uid that owns the socket at the first address, connected to the second.
pub type Owner = Arc<dyn Fn(SocketAddr, SocketAddr) -> io::Result<Option<u32>> + Send + Sync>;

pub struct Relay {
    hub: Arc<Hub>,
    owner: Owner,
    uid: u32,
    slots: ClientSlots,
    refusals: ClientSlots,
    open: AtomicUsize,
}

struct Client {
    read: BufReader<OwnedReadHalf>,
    write: OwnedWriteHalf,
}

#[derive(Clone, Copy)]
struct Ends {
    peer: SocketAddr,
    local: SocketAddr,
}

/// The connection to a server or proxy of the last request, for the next one that takes the same way.
struct Kept {
    way: Way,
    stream: Stream,
}

#[derive(PartialEq, Eq)]
struct Way {
    choice: Choice,
    /// The proxy as configured, with its sign-in.
    ticket: Option<Ticket>,
    /// `None` through an HTTP proxy: one connection serves every destination.
    to: Option<HostPort>,
}

impl Way {
    fn new(choice: &Choice, to: &HostPort, ticket: Option<&Ticket>) -> Self {
        let to = match choice {
            Choice::Http(_) | Choice::Https(_) => None,
            Choice::Direct | Choice::Socks5(_) => Some(to.clone()),
        };
        Self { choice: choice.clone(), ticket: ticket.cloned(), to }
    }
}

/// Whether nothing, not even the end, has arrived on an idle connection.
fn idle(stream: &mut Stream) -> bool {
    stream.fill_buf().now_or_never().is_none()
}

/// A request's destination and what of it goes on.
struct Target {
    at: HostPort,
    /// `host` or `host:port` as the client wrote it, without a sign-in.
    authority: String,
    /// The path and query, from `/`.
    path: String,
}

fn absolute(target: &str) -> Option<Target> {
    let rest = target.get(..7).filter(|s| s.eq_ignore_ascii_case("http://")).map(|_| &target[7..])?;
    let end = rest.find(['/', '?', '#']).unwrap_or(rest.len());
    let (authority, tail) = rest.split_at(end);
    let authority = authority.rsplit_once('@').map_or(authority, |(_, host)| host);
    let at = HostPort::parse(authority).or_else(|| host_name(authority).map(|host| HostPort { host, port: 80 }))?;
    let tail = tail.split('#').next().unwrap_or_default();
    let path = if tail.starts_with('/') { tail.to_owned() } else { format!("/{tail}") };
    Some(Target { at, authority: authority.to_owned(), path })
}

async fn refuse(client: &mut OwnedWriteHalf, status: &str, reason: &str) {
    let body = format!("andromeda proxy: {reason}\n");
    let head = format!(
        "HTTP/1.1 {status}\r\nContent-Type: text/plain; charset=utf-8\r\nContent-Length: {}\r\n\
         Connection: close\r\n\r\n",
        body.len()
    );
    let sent = async {
        client.write_all(head.as_bytes()).await?;
        client.write_all(body.as_bytes()).await?;
        client.shutdown().await
    };
    if let Err(e) = sent.await {
        log::debug!("answering a client: {e}");
    }
}

/// Takes what the client still sends until it closes or goes quiet: closing on unread bytes would reset the
/// connection and lose the answer.
async fn drain(client: &mut BufReader<OwnedReadHalf>) {
    let all = async {
        while let Ok(Ok(have)) = timeout(QUIET, client.fill_buf()).await
            && !have.is_empty()
        {
            let count = have.len();
            client.consume(count);
        }
    };
    if timeout(DRAIN, all).await.is_err() {
        log::debug!("a client went on sending");
    }
}

async fn fail(client: &mut Client, status: &str, reason: &str) {
    refuse(&mut client.write, status, reason).await;
    drain(&mut client.read).await;
}

/// The words of the reason a user reads; nothing of an address or a sign-in.
fn told(name: &str, reason: Reason) -> String {
    match reason {
        Reason::NoAnswer => format!("the proxy {name} does not answer"),
        Reason::WrongPassword => format!("the proxy {name} refused the name and password"),
        Reason::NeedsPassword => format!("the proxy {name} needs a name and password"),
        Reason::WindowsSignIn => format!("the proxy {name} wants a Windows sign-in, which is not supported"),
        Reason::SetupFile => format!("the setup file of {name} could not be used"),
    }
}

/// Why no route was there.
enum Missed {
    /// A proxy could not be reached.
    Proxy,
    /// A proxy took the connection and did not answer in time, which the destination can cause too.
    Reply,
    Target(String),
}

/// What a request needs of a route.
#[derive(Clone, Copy, PartialEq, Eq)]
enum Need {
    /// Bytes to the destination and back.
    Tunnel,
    /// Requests to it: through an HTTP proxy, the connection to the proxy is enough.
    Requests,
}

struct Ready {
    choice: Choice,
    stream: Stream,
    /// Kept from the request before.
    reused: bool,
}

impl Relay {
    pub fn new(hub: Arc<Hub>, owner: Owner, uid: u32) -> Arc<Self> {
        let (slots, refusals) = (ClientSlots::new(CONNECTIONS), ClientSlots::new(REFUSALS));
        Arc::new(Self { hub, owner, uid, slots, refusals, open: AtomicUsize::new(0) })
    }

    pub fn open(&self) -> usize {
        self.open.load(Ordering::Relaxed)
    }

    pub async fn serve(self: Arc<Self>, listener: TcpListener) {
        let mut wait = Backoff::new(Duration::from_millis(50), Duration::from_secs(5));
        loop {
            match listener.accept().await {
                Ok((stream, peer)) => {
                    wait.reset();
                    let Some(ends) = self.allowed(&stream, peer) else {
                        self.turn_away(stream);
                        continue;
                    };
                    let Some(slot) = self.slots.try_acquire() else {
                        log::warn!("too many connections; one refused");
                        // Nothing to lose if the client does not read it.
                        if let Err(e) = stream.try_write(b"HTTP/1.1 503 Service Unavailable\r\n\r\n") {
                            log::debug!("refusing a client: {e}");
                        }
                        continue;
                    };
                    let relay = self.clone();
                    relay.open.fetch_add(1, Ordering::Relaxed);
                    tokio::spawn(async move {
                        relay.client(stream, ends).await;
                        relay.open.fetch_sub(1, Ordering::Relaxed);
                        drop(slot);
                    });
                }
                // Out of descriptors and the like: rest rather than spin.
                Err(e) => {
                    log::warn!("accept: {e}");
                    tokio::time::sleep(wait.next_delay()).await;
                }
            }
        }
    }

    /// Only this user and root: the relay adds this user's password to what they send.
    fn allowed(&self, stream: &TcpStream, peer: SocketAddr) -> Option<Ends> {
        let owner = stream.local_addr().and_then(|local| Ok((local, (self.owner)(peer, local)?)));
        match owner {
            Ok((local, Some(uid))) if uid == self.uid || uid == 0 => Some(Ends { peer, local }),
            Ok((_, owner)) => {
                log::warn!(
                    "refused a connection of {}",
                    owner.map_or("an unknown user".into(), |u| format!("uid {u}"))
                );
                None
            }
            Err(e) => {
                log::warn!("refused a connection whose user could not be read: {e}");
                None
            }
        }
    }

    /// A refused connection has an allowance of its own, so it holds none of the owner's.
    fn turn_away(&self, stream: TcpStream) {
        let Some(place) = self.refusals.try_acquire() else { return };
        tokio::spawn(async move {
            let (read, mut write) = stream.into_split();
            let answer = async {
                refuse(&mut write, "403 Forbidden", "this is another user's relay").await;
                drain(&mut BufReader::new(read)).await;
            };
            if timeout(REFUSAL, answer).await.is_err() {
                log::debug!("a refused client went on");
            }
            drop(place);
        });
    }

    /// Returns once no process holds the client's end of the connection. One that only stopped sending still does,
    /// which its end of the stream cannot tell apart.
    async fn left(&self, ends: Ends) {
        loop {
            sleep(LEFT_CHECK).await;
            match (self.owner)(ends.peer, ends.local) {
                Ok(Some(_)) => {}
                Ok(None) => return,
                Err(e) => log::debug!("whether a client is still there: {e}"),
            }
        }
    }

    async fn client(&self, stream: TcpStream, ends: Ends) {
        if let Err(e) = stream.set_nodelay(true) {
            log::debug!("nodelay: {e}");
        }
        let (read, write) = stream.into_split();
        let mut client = Client { read: BufReader::new(read), write };
        let mut kept = None;
        loop {
            let head = match timeout(HEAD_TIMEOUT, http::read_head(&mut client.read)).await {
                Ok(Ok(Some(head))) => head,
                Ok(Err(HeadError::TooLarge)) => {
                    return fail(&mut client, "431 Request Header Fields Too Large", "the request head is too large")
                        .await;
                }
                Ok(Err(HeadError::Invalid)) => return fail(&mut client, "400 Bad Request", "not a request").await,
                Ok(Ok(None) | Err(HeadError::Io(_))) | Err(_) => return,
            };
            let Ok(request) = http::parse_request(&head) else {
                return fail(&mut client, "400 Bad Request", "not a request").await;
            };
            if request.method == "CONNECT" {
                return self.connect(client, &request).await;
            }
            if !self.forward(&mut client, ends, &request, &mut kept).await {
                if let Err(e) = client.write.shutdown().await {
                    log::debug!("closing a client: {e}");
                }
                return;
            }
        }
    }

    async fn plan(&self, client: &mut Client, host: &str, url: &str) -> Option<Plan> {
        match self.hub.plan(host, url).await {
            Ok(plan) => Some(plan),
            Err(refusal) => {
                if !refusal.detail.is_empty() {
                    log::info!("{}: {}", refusal.name, refusal.detail);
                }
                fail(client, "502 Bad Gateway", &told(&refusal.name, refusal.reason)).await;
                None
            }
        }
    }

    fn report(&self, plan: &Plan, result: Result<(), Reason>) {
        if let Some(ticket) = &plan.ticket {
            self.hub.report(ticket, result);
        }
    }

    fn refused(&self, plan: &Plan, choice: &Choice, demand: Demand) {
        if let Some(ticket) = &plan.ticket {
            self.hub.refused(ticket, choice, demand);
        }
    }

    /// Only a proxy's own answer says that it works.
    fn answered(&self, plan: &Plan, choice: &Choice) {
        if *choice != Choice::Direct {
            self.report(plan, Ok(()));
        }
    }

    /// The route taken. Going direct past a proxy that could not be reached leaves that one failing.
    fn ready(&self, plan: &Plan, choice: &Choice, stream: Stream, reused: bool) -> Ready {
        if *choice == Choice::Direct && self.hub.passed_over(&plan.choices) {
            self.report(plan, Err(Reason::NoAnswer));
        }
        Ready { choice: choice.clone(), stream, reused }
    }

    async fn open_route(&self, choice: &Choice, to: &HostPort, plan: &Plan, need: Need) -> Result<Stream, Failure> {
        let dialer = self.hub.dialer();
        match (choice, need) {
            (Choice::Http(at), Need::Requests) => dialer.proxy(at, false).await,
            (Choice::Https(at), Need::Requests) => dialer.proxy(at, true).await,
            (Choice::Http(_) | Choice::Https(_), Need::Tunnel) | (Choice::Direct | Choice::Socks5(_), _) => {
                dialer.tunnel(choice, to, plan.login_for(choice)).await
            }
        }
    }

    /// Tries the routes of `plan` in turn until one is there; a proxy that does not answer gives way to the next.
    /// `None`: the client has been told why none is.
    async fn try_routes(
        &self,
        client: &mut Client,
        plan: &Plan,
        to: &HostPort,
        need: Need,
        kept: &mut Option<Kept>,
    ) -> Option<Ready> {
        let mut missed = Missed::Target(String::new());
        for choice in &self.hub.in_turn(&plan.choices) {
            let way = Way::new(choice, to, plan.ticket.as_ref());
            if let Some(mut last) = kept.take_if(|last| last.way == way)
                && idle(&mut last.stream)
            {
                return Some(self.ready(plan, choice, last.stream, true));
            }
            match self.open_route(choice, to, plan, need).await {
                Ok(stream) => {
                    self.hub.reachable(choice);
                    return Some(self.ready(plan, choice, stream, false));
                }
                Err(Failure::Unreachable(why)) => {
                    log::info!("{}: {why}", plan.name);
                    missed = Missed::Proxy;
                    if let Some(ticket) = &plan.ticket {
                        self.hub.unreachable(ticket, choice);
                    }
                }
                Err(Failure::NoReply(why)) => {
                    log::info!("{}: {why}", plan.name);
                    if !matches!(missed, Missed::Proxy) {
                        missed = Missed::Reply;
                    }
                }
                Err(Failure::SignIn(demand)) => {
                    self.hub.reachable(choice);
                    self.refused(plan, choice, demand);
                    fail(client, "502 Bad Gateway", &told(&plan.name, demand.reason)).await;
                    return None;
                }
                Err(Failure::Target(why)) => {
                    log::debug!("{why}");
                    // A proxy that says so works; a direct connection says nothing about one.
                    if *choice != Choice::Direct {
                        self.hub.reachable(choice);
                        self.answered(plan, choice);
                        fail(client, "502 Bad Gateway", &why).await;
                        return None;
                    }
                    if matches!(missed, Missed::Target(_)) {
                        missed = Missed::Target(why);
                    }
                }
                Err(Failure::Refused(response, mut stream)) => {
                    self.hub.reachable(choice);
                    self.answered(plan, choice);
                    pass(client, &response, &mut stream).await;
                    return None;
                }
            }
        }
        let why = match missed {
            Missed::Proxy => {
                self.report(plan, Err(Reason::NoAnswer));
                told(&plan.name, Reason::NoAnswer)
            }
            Missed::Reply => told(&plan.name, Reason::NoAnswer),
            Missed::Target(why) => why,
        };
        fail(client, "502 Bad Gateway", &why).await;
        None
    }

    /// CONNECT: a tunnel, until either side is done with it.
    async fn connect(&self, mut client: Client, request: &Request) {
        let Some(at) = HostPort::parse(&request.target) else {
            return fail(&mut client, "400 Bad Request", "CONNECT takes a host and a port").await;
        };
        let url = match at.port {
            443 => format!("https://{}/", request.target.trim_end_matches(":443")),
            _ => format!("https://{}/", request.target),
        };
        let Some(plan) = self.plan(&mut client, &at.host, &url).await else { return };
        let ready = self.try_routes(&mut client, &plan, &at, Need::Tunnel, &mut None).await;
        let Some(Ready { choice, stream: mut upstream, .. }) = ready else { return };
        self.answered(&plan, &choice);
        if client.write.write_all(b"HTTP/1.1 200 Connection established\r\n\r\n").await.is_err() {
            return;
        }
        let mut client = tokio::io::join(client.read, client.write);
        if let Err(e) = tokio::io::copy_bidirectional(&mut client, &mut upstream).await {
            log::debug!("a tunnel ended: {e}");
        }
    }

    /// An absolute-form request and its answer. Returns whether the client's connection takes another.
    async fn forward(&self, client: &mut Client, ends: Ends, request: &Request, kept: &mut Option<Kept>) -> bool {
        let Some(target) = absolute(&request.target) else {
            fail(client, "400 Bad Request", "only http:// requests and CONNECT pass").await;
            return false;
        };
        let Ok(body) = http::request_body(request) else {
            fail(client, "400 Bad Request", "the request's length is not clear").await;
            return false;
        };
        let url = format!("http://{}{}", target.authority, target.path);
        let Some(plan) = self.plan(client, &target.at.host, &url).await else { return false };
        // A kept connection can close just as it is used: a request that may be repeated takes a new one then.
        let repeatable = body == Body::Empty && matches!(request.method.as_str(), "GET" | "HEAD" | "OPTIONS");
        let (choice, proxied, exchanged) = loop {
            let Some(ready) = self.try_routes(client, &plan, &target.at, Need::Requests, kept).await else {
                return false;
            };
            let proxied = matches!(ready.choice, Choice::Http(_) | Choice::Https(_));
            // Past a SOCKS proxy these bytes reach the server itself, which never gets the sign-in.
            let head = rewritten(request, &target, proxied, plan.login_for(&ready.choice).filter(|_| proxied));
            match exchange(client, ready.stream, &head, body, request, proxied, self.left(ends)).await {
                Exchange::NoAnswer(why) if ready.reused && repeatable => {
                    log::debug!("a kept connection had closed: {why}");
                }
                exchanged => break (ready.choice, proxied, exchanged),
            }
        };
        let way = Way::new(&choice, &target.at, plan.ticket.as_ref());
        match exchanged {
            Exchange::Done { reuse, again, unread } => {
                self.answered(&plan, &choice);
                *kept = reuse.map(|stream| Kept { way, stream });
                if unread {
                    if let Err(e) = client.write.shutdown().await {
                        log::debug!("closing a client: {e}");
                    }
                    drain(&mut client.read).await;
                }
                again
            }
            Exchange::SignIn(response) => {
                let demand = sign_in(&response, plan.login_for(&choice).is_some());
                self.refused(&plan, &choice, demand);
                fail(client, "502 Bad Gateway", &told(&plan.name, demand.reason)).await;
                false
            }
            Exchange::NoAnswer(why) => {
                log::info!("{}: {why}", plan.name);
                if proxied {
                    self.report(&plan, Err(Reason::NoAnswer));
                    fail(client, "502 Bad Gateway", &told(&plan.name, Reason::NoAnswer)).await;
                } else {
                    fail(client, "502 Bad Gateway", "the server did not answer").await;
                }
                false
            }
            Exchange::BadUpload => {
                fail(client, "400 Bad Request", "the request's body did not arrive whole").await;
                false
            }
            Exchange::Broken => false,
        }
    }
}

fn rewritten(request: &Request, target: &Target, proxied: bool, login: Option<&Login>) -> Vec<u8> {
    let start = if proxied {
        format!("{} http://{}{} HTTP/1.{}\r\n", request.method, target.authority, target.path, request.minor)
    } else {
        format!("{} {} HTTP/1.{}\r\n", request.method, target.path, request.minor)
    };
    let mut head = start.into_bytes();
    head.extend_from_slice(format!("Host: {}\r\n", target.authority).as_bytes());
    let named = request.headers.words("connection");
    let upgrade = named.iter().any(|w| w == "upgrade") && request.headers.all("upgrade").next().is_some();
    request.headers.write(&mut head, |name| {
        let framing = matches!(name, "content-length" | "transfer-encoding");
        let own = matches!(name, "host" | "connection" | "keep-alive" | "te") || name.starts_with("proxy-");
        !own && (framing || (upgrade && name == "upgrade") || !named.iter().any(|w| w == name))
    });
    if upgrade {
        head.extend_from_slice(b"Connection: Upgrade\r\n");
    }
    if let Some(login) = login {
        head.extend_from_slice(format!("Proxy-Authorization: {}\r\n", login.basic()).as_bytes());
    }
    head.extend_from_slice(b"\r\n");
    head
}

fn response_head(response: &Response, minor: u8, keep: bool, upgrade: bool) -> Vec<u8> {
    let mut head = format!("HTTP/1.{minor} {} {}\r\n", response.status, response.reason).into_bytes();
    let named = response.headers.words("connection");
    response.headers.write(&mut head, |name| {
        let framing = matches!(name, "content-length" | "transfer-encoding");
        let own = matches!(name, "connection" | "keep-alive") || name.starts_with("proxy-");
        !own && (framing || (upgrade && name == "upgrade") || !named.iter().any(|w| w == name))
    });
    if upgrade {
        head.extend_from_slice(b"Connection: Upgrade\r\n");
    } else if !keep {
        head.extend_from_slice(b"Connection: close\r\n");
    } else if minor == 0 {
        head.extend_from_slice(b"Connection: keep-alive\r\n");
    }
    head.extend_from_slice(b"\r\n");
    head
}

/// An HTTP proxy's own refusal of a CONNECT, passed on, then the end of the connection.
async fn pass(client: &mut Client, response: &Response, upstream: &mut Stream) {
    let Ok(body) = http::response_body(response, "CONNECT") else {
        return fail(client, "502 Bad Gateway", "the proxy's answer is not clear").await;
    };
    let sent = async {
        client.write.write_all(&response_head(response, 1, false, false)).await.map_err(Cut::To)?;
        http::copy_body(upstream, &mut client.write, body).await?;
        client.write.shutdown().await.map_err(Cut::To)
    };
    match timeout(HEAD_TIMEOUT, sent).await {
        Ok(Ok(())) => drain(&mut client.read).await,
        Ok(Err(e)) => log::debug!("passing a refusal on: {e}"),
        Err(_) => log::debug!("passing a refusal on took too long"),
    }
}

fn keeps_alive(minor: u8, words: &[String]) -> bool {
    !words.iter().any(|w| w == "close") && (minor >= 1 || words.iter().any(|w| w == "keep-alive"))
}

enum Exchange {
    Done {
        reuse: Option<Stream>,
        again: bool,
        /// The answer came before the request's body had all gone on.
        unread: bool,
    },
    /// The proxy answered 407.
    SignIn(Response),
    /// Nothing came back; the client has not been told anything.
    NoAnswer(String),
    /// The request's body ended early or is not well framed, and no answer has begun.
    BadUpload,
    /// Ended part way, or the client left: nothing more to say to it.
    Broken,
}

/// Why no answer head came.
enum Lost {
    Server(String),
    Client,
}

/// How a response went back to the client.
struct Passed {
    /// The request's body reached the server whole.
    uploaded: bool,
    /// The client's connection takes another request.
    keep: bool,
    /// So does the server's.
    reusable: bool,
}

/// The next response head from `upstream`; interim ones (100, 103) go straight to the client.
async fn answer_head<W: AsyncWrite + Unpin>(
    upstream: &mut (impl AsyncBufRead + Unpin),
    client: &mut W,
    minor: u8,
) -> Result<Response, Lost> {
    let server = |e: HeadError| Lost::Server(format!("{e:?}"));
    loop {
        let head = http::read_head(upstream).await.map_err(server)?;
        let head = head.ok_or_else(|| Lost::Server("the connection closed".into()))?;
        let response = http::parse_response(&head).map_err(server)?;
        if !(100..200).contains(&response.status) || response.status == 101 {
            return Ok(response);
        }
        if minor >= 1 {
            let sent = async {
                client.write_all(&head).await?;
                client.flush().await
            };
            sent.await.map_err(|e| {
                log::debug!("passing on an interim answer: {e}");
                Lost::Client
            })?;
        }
    }
}

async fn exchange(
    client: &mut Client,
    mut upstream: Stream,
    head: &[u8],
    body: Body,
    request: &Request,
    proxied: bool,
    left: impl Future<Output = ()>,
) -> Exchange {
    let sent = async {
        upstream.write_all(head).await?;
        upstream.flush().await
    };
    if let Err(e) = sent.await {
        return Exchange::NoAnswer(e.to_string());
    }
    let (read, mut upstream_write) = tokio::io::split(upstream);
    let mut upstream_read = BufReader::new(read);
    let upload = http::copy_body(&mut client.read, &mut upstream_write, body);
    let passed = match answer(upload, left, &mut upstream_read, &mut client.write, request, proxied).await {
        Ok(passed) => passed,
        Err(exchange) => return exchange,
    };
    let Some(passed) = passed else {
        // Upgraded: from here the two only carry bytes, first those already read, which `unsplit` would drop.
        let mut client = tokio::io::join(&mut client.read, &mut client.write);
        let mut upstream = tokio::io::join(upstream_read, upstream_write);
        if let Err(e) = tokio::io::copy_bidirectional(&mut client, &mut upstream).await {
            log::debug!("an upgraded connection ended: {e}");
        }
        return Exchange::Done { reuse: None, again: false, unread: false };
    };
    // Bytes the server sent past its answer would be taken for the next one.
    let clean = upstream_read.buffer().is_empty();
    let upstream = upstream_read.into_inner().unsplit(upstream_write);
    let reusable = passed.reusable && passed.uploaded && clean;
    Exchange::Done {
        reuse: reusable.then_some(upstream),
        again: passed.keep && passed.uploaded,
        unread: !passed.uploaded,
    }
}

/// Lets an upload finish, for a client that is gone.
async fn deliver(upload: impl Future<Output = Result<(), Cut>>) {
    match timeout(LAST_UPLOAD, upload).await {
        Ok(Ok(())) => {}
        Ok(Err(e)) => log::debug!("what a gone client had sent: {e}"),
        Err(_) => log::debug!("what a gone client had sent was not taken"),
    }
}

/// Sends the response back while `upload` sends the request's body: a server may answer before it has it all. Ends
/// when `left` says the client is gone. `None` once the head of an upgrade went back.
async fn answer(
    upload: impl Future<Output = Result<(), Cut>>,
    left: impl Future<Output = ()>,
    upstream: &mut (impl AsyncBufRead + Unpin),
    client: &mut OwnedWriteHalf,
    request: &Request,
    proxied: bool,
) -> Result<Option<Passed>, Exchange> {
    let mut upload = std::pin::pin!(upload.fuse());
    let mut left = std::pin::pin!(left);
    let mut uploaded = None;
    let response = {
        let head = answer_head(upstream, client, request.minor);
        let mut head = std::pin::pin!(head);
        loop {
            tokio::select! {
                biased;
                sent = &mut upload, if uploaded.is_none() => match sent {
                    Ok(()) => uploaded = Some(true),
                    // The server takes no more of it; it may have said why.
                    Err(Cut::To(_)) => uploaded = Some(false),
                    // The server will never have the whole request.
                    Err(Cut::From(e)) => {
                        log::debug!("a request's body: {e}");
                        return Err(Exchange::BadUpload);
                    }
                },
                response = &mut head => break response,
                () = &mut left => break Err(Lost::Client),
            }
        }
    };
    let response = match response {
        Ok(response) => response,
        Err(Lost::Server(why)) => return Err(Exchange::NoAnswer(why)),
        Err(Lost::Client) => {
            if uploaded.is_none() {
                deliver(upload).await;
            }
            return Err(Exchange::Broken);
        }
    };
    if proxied && response.status == 407 {
        return Err(Exchange::SignIn(response));
    }
    let upgrade = response.status == 101;
    let down = http::response_body(&response, &request.method).map_err(|_| Exchange::Broken)?;
    let words = [request.headers.words("connection"), request.headers.words("proxy-connection")].concat();
    let keep = !upgrade && down != Body::Close && uploaded == Some(true) && keeps_alive(request.minor, &words);
    let back = async {
        let head = response_head(&response, request.minor, keep, upgrade);
        client.write_all(&head).await.map_err(Cut::To)?;
        client.flush().await.map_err(Cut::To)?;
        if upgrade { Ok(()) } else { http::copy_body(upstream, client, down).await }
    };
    let mut back = std::pin::pin!(back);
    let passed = loop {
        tokio::select! {
            biased;
            sent = &mut upload, if uploaded.is_none() => uploaded = Some(sent.is_ok()),
            passed = &mut back => break Some(passed),
            () = &mut left => break None,
        }
    };
    match passed {
        Some(Ok(())) => {}
        Some(Err(e)) => {
            log::debug!("an answer ended early: {e}");
            return Err(Exchange::Broken);
        }
        None => {
            if uploaded.is_none() {
                deliver(upload).await;
            }
            return Err(Exchange::Broken);
        }
    }
    let reusable = down != Body::Close && keeps_alive(response.minor, &response.headers.words("connection"));
    Ok((!upgrade).then_some(Passed { uploaded: uploaded == Some(true), keep, reusable }))
}
