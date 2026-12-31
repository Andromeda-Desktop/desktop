//! The way out: direct, through an HTTP proxy (plain or TLS) or through a SOCKS5 proxy.

use std::net::{IpAddr, SocketAddr};
use std::sync::Arc;
use std::time::Duration;

use base64::Engine as _;
use rustls::pki_types::{CertificateDer, ServerName};
use tokio::io::{AsyncRead, AsyncReadExt, AsyncWrite, AsyncWriteExt, BufReader};
use tokio::net::TcpStream;
use tokio::time::timeout;
use tokio_rustls::TlsConnector;

use crate::http::{self, Response};
use crate::keyring::Secret;
use crate::route::{Choice, HostPort};
use crate::state::Reason;

pub trait Io: AsyncRead + AsyncWrite + Unpin + Send {}
impl<T: AsyncRead + AsyncWrite + Unpin + Send> Io for T {}

pub type Stream = BufReader<Box<dyn Io>>;

pub struct Login {
    pub user: String,
    pub password: Secret,
}

impl Login {
    /// The value of `Proxy-Authorization`.
    pub fn basic(&self) -> String {
        let pair = format!("{}:{}", self.user, self.password.reveal());
        format!("Basic {}", base64::engine::general_purpose::STANDARD.encode(pair))
    }
}

#[derive(Debug)]
pub enum Failure {
    /// The proxy does not answer, or does not speak its protocol: the next route may be tried.
    Unreachable(String),
    /// The proxy wants a sign-in it did not get.
    SignIn(Demand),
    /// The route works and the destination does not.
    Target(String),
    /// An HTTP proxy's answer to CONNECT that is neither a tunnel nor about signing in.
    Refused(Response, Stream),
}

impl std::fmt::Debug for dyn Io {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        f.write_str("stream")
    }
}

#[derive(Clone, Copy, Debug)]
pub struct Timeouts {
    /// One TCP or TLS connect.
    pub connect: Duration,
    /// The proxy's answer, which waits for its own connect to the destination.
    pub reply: Duration,
}

impl Default for Timeouts {
    fn default() -> Self {
        Self { connect: Duration::from_secs(15), reply: Duration::from_secs(60) }
    }
}

/// What a proxy that wants a sign-in asks for.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Demand {
    pub reason: Reason,
    /// It takes a name and password: `Basic`, or SOCKS5's own.
    pub takes_password: bool,
}

/// What a 407 means.
pub fn sign_in(response: &Response, sent: bool) -> Demand {
    let offered: Vec<String> = response
        .headers
        .all("proxy-authenticate")
        .filter_map(|v| String::from_utf8_lossy(v).split_whitespace().next().map(str::to_ascii_lowercase))
        .collect();
    let takes_password = offered.iter().any(|s| s == "basic");
    let reason = if !takes_password && offered.iter().any(|s| s == "ntlm" || s == "negotiate") {
        Reason::WindowsSignIn
    } else if sent {
        Reason::WrongPassword
    } else {
        Reason::NeedsPassword
    };
    Demand { reason, takes_password }
}

fn demand(reason: Reason) -> Failure {
    let takes_password = reason != Reason::WindowsSignIn;
    Failure::SignIn(Demand { reason, takes_password })
}

pub struct Dialer {
    tls: TlsConnector,
    timeouts: Timeouts,
    /// The relay's own port: a route that leads back to it would loop.
    own: u16,
}

impl Dialer {
    pub fn new(roots: &[CertificateDer<'static>], timeouts: Timeouts, own: u16) -> Result<Self, rustls::Error> {
        let mut store = rustls::RootCertStore::empty();
        store.add_parsable_certificates(roots.iter().cloned());
        let provider = Arc::new(rustls::crypto::ring::default_provider());
        let config = rustls::ClientConfig::builder_with_provider(provider)
            .with_safe_default_protocol_versions()?
            .with_root_certificates(store)
            .with_no_client_auth();
        Ok(Self { tls: TlsConnector::from(Arc::new(config)), timeouts, own })
    }

    fn loops(&self, address: SocketAddr) -> bool {
        let ip = address.ip().to_canonical();
        address.port() == self.own && (ip.is_loopback() || ip.is_unspecified())
    }

    async fn tcp(&self, to: &HostPort) -> Result<TcpStream, String> {
        let attempt = async {
            let mut last = format!("{} has no address", to.host);
            let addresses: Vec<SocketAddr> = match to.host.parse::<IpAddr>() {
                Ok(ip) => vec![SocketAddr::new(ip, to.port)],
                Err(_) => tokio::net::lookup_host((to.host.as_str(), to.port))
                    .await
                    .map_err(|e| format!("{}: {e}", to.host))?
                    .collect(),
            };
            for address in addresses {
                if self.loops(address) {
                    last = "the address leads back to the relay".into();
                    continue;
                }
                match TcpStream::connect(address).await {
                    Ok(stream) => return Ok(stream),
                    Err(e) => last = format!("{to}: {e}"),
                }
            }
            Err(last)
        };
        let stream = timeout(self.timeouts.connect, attempt).await.map_err(|_| format!("{to}: timed out"))??;
        stream.set_nodelay(true).map_err(|e| e.to_string())?;
        Ok(stream)
    }

    /// A connection to an HTTP proxy, over TLS for an `https://` one.
    pub async fn proxy(&self, at: &HostPort, tls: bool) -> Result<Stream, Failure> {
        let tcp = self.tcp(at).await.map_err(Failure::Unreachable)?;
        if !tls {
            return Ok(BufReader::new(Box::new(tcp)));
        }
        let name = ServerName::try_from(at.host.clone()).map_err(|e| Failure::Unreachable(e.to_string()))?;
        match timeout(self.timeouts.connect, self.tls.connect(name, tcp)).await {
            Ok(Ok(stream)) => Ok(BufReader::new(Box::new(stream))),
            Ok(Err(e)) => Err(Failure::Unreachable(format!("{at}: {e}"))),
            Err(_) => Err(Failure::Unreachable(format!("{at}: timed out"))),
        }
    }

    /// A connection that carries bytes to `target` and back.
    pub async fn tunnel(&self, route: &Choice, target: &HostPort, login: Option<&Login>) -> Result<Stream, Failure> {
        match route {
            Choice::Direct => {
                let stream = self.tcp(target).await.map_err(Failure::Target)?;
                Ok(BufReader::new(Box::new(stream)))
            }
            Choice::Http(at) => self.connect(self.proxy(at, false).await?, target, login).await,
            Choice::Https(at) => self.connect(self.proxy(at, true).await?, target, login).await,
            Choice::Socks5(at) => {
                let stream = self.tcp(at).await.map_err(Failure::Unreachable)?;
                let mut stream: Stream = BufReader::new(Box::new(stream));
                timeout(self.timeouts.reply, socks5(&mut stream, target, login))
                    .await
                    .map_err(|_| Failure::Unreachable(format!("{at}: timed out")))??;
                Ok(stream)
            }
        }
    }

    async fn connect(&self, mut proxy: Stream, target: &HostPort, login: Option<&Login>) -> Result<Stream, Failure> {
        let sign_in_line =
            login.map_or_else(String::new, |login| format!("Proxy-Authorization: {}\r\n", login.basic()));
        let head = format!("CONNECT {target} HTTP/1.1\r\nHost: {target}\r\n{sign_in_line}\r\n");
        let exchange = async {
            proxy.write_all(head.as_bytes()).await?;
            proxy.flush().await?;
            let head = http::read_head(&mut proxy).await?.ok_or(http::HeadError::Invalid)?;
            http::parse_response(&head)
        };
        let response: Response = match timeout(self.timeouts.reply, exchange).await {
            Ok(Ok(response)) => response,
            Ok(Err(e)) => return Err(Failure::Unreachable(format!("no answer to CONNECT: {e:?}"))),
            Err(_) => return Err(Failure::Unreachable("no answer to CONNECT in time".into())),
        };
        match response.status {
            200..=299 => Ok(proxy),
            407 => Err(Failure::SignIn(sign_in(&response, login.is_some()))),
            _ => Err(Failure::Refused(response, proxy)),
        }
    }
}

fn broken(e: impl std::fmt::Display) -> Failure {
    Failure::Unreachable(format!("SOCKS5: {e}"))
}

/// RFC 1928 and RFC 1929. Host names go to the proxy to resolve.
async fn socks5(stream: &mut Stream, target: &HostPort, login: Option<&Login>) -> Result<(), Failure> {
    let greeting: &[u8] = if login.is_some() { &[5, 2, 0, 2] } else { &[5, 1, 0] };
    stream.write_all(greeting).await.map_err(broken)?;
    let mut chosen = [0; 2];
    stream.read_exact(&mut chosen).await.map_err(broken)?;
    match (chosen, login) {
        ([5, 0], _) => {}
        ([5, 2], Some(login)) => {
            let (user, password) = (login.user.as_bytes(), login.password.reveal().as_bytes());
            let (Ok(ulen), Ok(plen)) = (u8::try_from(user.len()), u8::try_from(password.len())) else {
                return Err(demand(Reason::WrongPassword));
            };
            let message = [&[1, ulen][..], user, &[plen], password].concat();
            stream.write_all(&message).await.map_err(broken)?;
            let mut answer = [0; 2];
            stream.read_exact(&mut answer).await.map_err(broken)?;
            if answer[1] != 0 {
                return Err(demand(Reason::WrongPassword));
            }
        }
        // None of the offered ways: without a sign-in the proxy may take one; with it, it wants another kind.
        ([5, 0xff], None) => return Err(demand(Reason::NeedsPassword)),
        ([5, 0xff], Some(_)) => return Err(demand(Reason::WindowsSignIn)),
        _ => return Err(broken("not a SOCKS5 proxy")),
    }
    let mut request = vec![5, 1, 0];
    match target.host.parse::<IpAddr>() {
        Ok(IpAddr::V4(ip)) => {
            request.push(1);
            request.extend_from_slice(&ip.octets());
        }
        Ok(IpAddr::V6(ip)) => {
            request.push(4);
            request.extend_from_slice(&ip.octets());
        }
        Err(_) => {
            let length = u8::try_from(target.host.len()).map_err(|_| Failure::Target("the name is too long".into()))?;
            request.extend_from_slice(&[3, length]);
            request.extend_from_slice(target.host.as_bytes());
        }
    }
    request.extend_from_slice(&target.port.to_be_bytes());
    stream.write_all(&request).await.map_err(broken)?;
    let mut reply = [0; 4];
    stream.read_exact(&mut reply).await.map_err(broken)?;
    if reply[0] != 5 {
        return Err(broken("not a SOCKS5 proxy"));
    }
    if reply[1] != 0 {
        return Err(Failure::Target(format!("the proxy could not reach {target} (code {})", reply[1])));
    }
    let bound = match reply[3] {
        1 => 4,
        4 => 16,
        3 => usize::from(stream.read_u8().await.map_err(broken)?),
        _ => return Err(broken("an unknown address type")),
    };
    let mut rest = vec![0; bound + 2];
    stream.read_exact(&mut rest).await.map_err(broken)?;
    Ok(())
}
