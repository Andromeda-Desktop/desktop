//! What every ureq agent of this workspace is made from: TLS by ring, its one crypto library. ureq brings none in this
//! build, so an agent made another way cannot reach an https address.

#[cfg(feature = "peer")]
use std::io::{self, Read as _, Write as _};
#[cfg(feature = "peer")]
use std::net::{SocketAddr, TcpStream};
use std::sync::Arc;

use rustls::crypto::CryptoProvider;
use ureq::config::ConfigBuilder;
use ureq::tls::{RootCerts, TlsConfig};
use ureq::typestate::AgentScope;
#[cfg(feature = "peer")]
use ureq::unversioned::resolver::DefaultResolver;
#[cfg(feature = "peer")]
use ureq::unversioned::transport::{
    Buffers, ConnectProxyConnector, ConnectionDetails, Connector, Either, LazyBuffers, NextTimeout, RustlsConnector,
    TcpConnector, Transport,
};

#[cfg(feature = "peer")]
use crate::proxy::Relay;

/// The one crypto library of this workspace, also for rustls that is used without ureq.
#[must_use]
#[expect(deprecated, reason = "ring has no post-quantum keys; aws-lc would add cmake and a second C library to builds")]
pub fn ring() -> Arc<CryptoProvider> {
    Arc::new(rustls::crypto::ring::default_provider())
}

/// TLS with ring, trusting `roots`.
#[must_use]
pub fn tls(roots: RootCerts) -> TlsConfig {
    TlsConfig::builder().root_certs(roots).unversioned_rustls_crypto_provider(ring()).build()
}

/// An agent's configuration, with ureq's own root certificates.
#[must_use]
pub fn config() -> ConfigBuilder<AgentScope> {
    ureq::Agent::config_builder().tls_config(tls(RootCerts::WebPki))
}

/// `config` as an agent that sends through `relay`, and not a byte to its port before the kernel says that the
/// relay's person holds the other end of the connection: for what is downloaded in their name.
#[cfg(feature = "peer")]
pub fn checked(config: ConfigBuilder<AgentScope>, relay: &Relay) -> Result<ureq::Agent, ureq::Error> {
    let config = config.proxy(Some(relay.proxy()?)).build();
    // ureq's own chain, with ours before its TCP connector, which takes every other address.
    let chain = ().chain(ConnectProxyConnector::default()).chain(ToRelay(relay.clone()));
    let chain = chain.chain(TcpConnector::default()).chain(RustlsConnector::default());
    Ok(ureq::Agent::with_parts(config, chain, DefaultResolver::default()))
}

/// Makes the connections to the relay, as only the one who made a connection knows its local port.
#[cfg(feature = "peer")]
#[derive(Debug)]
struct ToRelay(Relay);

#[cfg(feature = "peer")]
impl<In: Transport> Connector<In> for ToRelay {
    type Out = Either<In, Checked>;

    fn connect(&self, details: &ConnectionDetails, chained: Option<In>) -> Result<Option<Self::Out>, ureq::Error> {
        if let Some(transport) = chained {
            return Ok(Some(Either::A(transport)));
        }
        let relay = SocketAddr::V4(self.0.address());
        if !details.addrs.contains(&relay) {
            return Ok(None);
        }
        let stream = match details.timeout.not_zero() {
            Some(limit) => TcpStream::connect_timeout(&relay, *limit)?,
            None => TcpStream::connect(relay)?,
        };
        self.0.took(stream.local_addr()?)?;
        if details.config.no_delay() {
            stream.set_nodelay(true)?;
        }
        let buffers = LazyBuffers::new(details.config.input_buffer_size(), details.config.output_buffer_size());
        Ok(Some(Either::B(Checked { stream, buffers })))
    }
}

/// A connection that the relay's person took. ureq's own TCP transport cannot be made from a stream outside of it.
#[cfg(feature = "peer")]
#[derive(Debug)]
struct Checked {
    stream: TcpStream,
    buffers: LazyBuffers,
}

#[cfg(feature = "peer")]
impl Transport for Checked {
    fn buffers(&mut self) -> &mut dyn Buffers {
        &mut self.buffers
    }

    fn transmit_output(&mut self, amount: usize, timeout: NextTimeout) -> Result<(), ureq::Error> {
        let timeout = timeout.for_write();
        self.stream.set_write_timeout(limit(timeout)?)?;
        self.stream.write_all(&self.buffers.output()[..amount]).map_err(|e| failed(e, timeout))
    }

    fn await_input(&mut self, timeout: NextTimeout) -> Result<bool, ureq::Error> {
        let timeout = timeout.for_read();
        self.stream.set_read_timeout(limit(timeout)?)?;
        let input = self.buffers.input_append_buf();
        let amount = loop {
            match self.stream.read(input) {
                Err(e) if e.kind() == io::ErrorKind::Interrupted => {}
                read => break read.map_err(|e| failed(e, timeout))?,
            }
        };
        self.buffers.input_appended(amount);
        Ok(amount > 0)
    }

    /// Whether the pool may use it again: open, with nothing sent that was not asked for.
    fn is_open(&mut self) -> bool {
        let quiet = || -> io::Result<bool> {
            self.stream.set_nonblocking(true)?;
            let quiet = matches!(self.stream.peek(&mut [0]), Err(e) if e.kind() == io::ErrorKind::WouldBlock);
            self.stream.set_nonblocking(false)?;
            Ok(quiet)
        };
        quiet().unwrap_or(false)
    }
}

/// What the socket may wait; an error once the time is used up.
#[cfg(feature = "peer")]
fn limit(timeout: NextTimeout) -> Result<Option<std::time::Duration>, ureq::Error> {
    if timeout.after.is_zero() {
        return Err(ureq::Error::Timeout(timeout.reason));
    }
    Ok(timeout.not_zero().map(|after| *after))
}

#[cfg(feature = "peer")]
fn failed(error: io::Error, timeout: NextTimeout) -> ureq::Error {
    match error.kind() {
        io::ErrorKind::WouldBlock | io::ErrorKind::TimedOut => ureq::Error::Timeout(timeout.reason),
        _ => error.into(),
    }
}

#[cfg(test)]
#[allow(clippy::unwrap_used)]
mod tests {
    use std::net::TcpListener;
    use std::time::Duration;

    use super::*;

    #[test]
    fn an_agent_made_here_begins_a_tls_handshake() {
        let listener = TcpListener::bind("127.0.0.1:0").unwrap();
        let address = listener.local_addr().unwrap();
        let server = std::thread::spawn(move || {
            let mut first = [0; 1];
            std::io::Read::read_exact(&mut listener.accept().unwrap().0, &mut first).unwrap();
            first[0]
        });
        let agent: ureq::Agent = config().timeout_global(Some(Duration::from_secs(10))).build().into();
        let failed = agent.get(format!("https://{address}/")).call().unwrap_err().to_string();
        assert!(!failed.contains("CryptoProvider"), "{failed}");
        // A handshake record.
        assert_eq!(server.join().unwrap(), 22);
    }
}
