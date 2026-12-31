//! andromeda-proxy: the relay the session's apps send their traffic to, which takes the proxy of the network in use.
//! Session bus, `org.andromeda.Proxy1`; no root. `andromeda-proxy resolve` answers one setup file question.

use std::net::{Ipv4Addr, SocketAddr};
use std::os::unix::fs::DirBuilderExt as _;
use std::path::{Path, PathBuf};
use std::process::ExitCode;
use std::sync::Arc;
use std::time::Duration;

use andromeda_proxy::dial::{Dialer, Timeouts};
use andromeda_proxy::hub::{Config, Hub};
use andromeda_proxy::keyring::SecretService;
use andromeda_proxy::publish::{Gsettings, Publisher};
use andromeda_proxy::relay::Relay;
use andromeda_proxy::service::{self, Publication, Service};
use andromeda_proxy::{list, listener, network, pac};
use andromeda_rt::Shutdown;
use andromeda_rt::logged::Logged as _;
use andromeda_rt::{file, peer, proxy};
use anyhow::{Context, Result, bail};
use listenfd::ListenFd;
use tokio::net::TcpListener;

/// Name lookups of many connections share these.
const BLOCKING_THREADS: usize = 64;
/// How long the service stays after a call while the session was never told of it.
const IDLE_EXIT: Duration = Duration::from_secs(60);
const IDLE_CHECK: Duration = Duration::from_secs(10);
const SCRIPT_LIMIT: Duration = Duration::from_secs(5);
/// A session that ends must not wait for a bus that is already going.
const END_LIMIT: Duration = Duration::from_secs(5);

fn main() -> ExitCode {
    match std::env::args().nth(1).as_deref() {
        Some("resolve") => return pac::helper(),
        Some(_) => {
            eprintln!("usage: andromeda-proxy [resolve]");
            return ExitCode::from(2);
        }
        None => {}
    }
    andromeda_rt::crash::init("andromeda-proxy");
    // Read while this is the only thread: it takes the variables out of the environment.
    let passed = ListenFd::from_env();
    match andromeda_rt::run(BLOCKING_THREADS, |shutdown| serve(shutdown, passed)) {
        Ok(()) => ExitCode::SUCCESS,
        Err(e) => {
            log::error!("{e:#}");
            ExitCode::FAILURE
        }
    }
}

fn directory(variable: &str) -> Option<PathBuf> {
    std::env::var_os(variable).map(PathBuf::from).filter(|p| p.is_absolute())
}

fn private(path: &Path) -> std::io::Result<()> {
    std::fs::DirBuilder::new().recursive(true).mode(0o700).create(path)
}

/// The socket systemd held, else the last port again for an app that outlived the relay, else any free one.
async fn listen(passed: ListenFd, previous: Option<u16>) -> std::io::Result<TcpListener> {
    if let Some(socket) = listener::stored(passed) {
        socket.set_nonblocking(true)?;
        return TcpListener::from_std(socket);
    }
    let last = match previous {
        Some(port) => TcpListener::bind((Ipv4Addr::LOCALHOST, port))
            .await
            .inspect_err(|e| log::warn!("the last port {port}: {e}"))
            .ok(),
        None => None,
    };
    let bound = match last {
        Some(bound) => bound,
        None => TcpListener::bind((Ipv4Addr::LOCALHOST, 0)).await?,
    };
    let bound = bound.into_std()?;
    listener::keep(&bound).logged("give systemd the socket to hold");
    TcpListener::from_std(bound)
}

async fn serve(shutdown: Shutdown, passed: ListenFd) -> Result<()> {
    let home = directory("HOME").context("no HOME")?;
    let state = directory("XDG_STATE_HOME").unwrap_or_else(|| home.join(".local/state")).join("andromeda/proxy");
    let runtime = directory("XDG_RUNTIME_DIR").context("no XDG_RUNTIME_DIR")?.join("andromeda-proxy");
    private(&state).with_context(|| state.display().to_string())?;
    private(&runtime).with_context(|| runtime.display().to_string())?;

    let session = zbus::Connection::session().await.context("the session bus")?;
    let daemon = zbus::fdo::DBusProxy::new(&session).await?;
    if daemon.name_has_owner(service::NAME.try_into()?).await? {
        bail!("another andromeda-proxy runs");
    }

    let previous = match tokio::fs::read_to_string(state.join("port")).await {
        Ok(text) => text.trim().parse().ok(),
        Err(e) if e.kind() == std::io::ErrorKind::NotFound => None,
        Err(e) => {
            log::warn!("the last port: {e}");
            None
        }
    };
    let socket = listen(passed, previous).await.context("listen on 127.0.0.1")?;
    let port = socket.local_addr().map(|a: SocketAddr| a.port())?;
    if let Some(previous) = previous
        && previous != port
    {
        log::warn!("the port {previous} is taken; the relay is now on {port}");
    }

    let loaded = tokio::task::spawn_blocking({
        let state = state.clone();
        move || list::load(&state)
    })
    .await?
    .context("read the list")?;
    if let Some(moved) = loaded.moved {
        log::error!("the list file could not be read and was kept as {}", moved.display());
    }

    let certs = tokio::task::spawn_blocking(rustls_native_certs::load_native_certs).await?;
    for error in &certs.errors {
        log::warn!("the system's certificates: {error}");
    }
    let dialer = Dialer::new(&certs.certs, Timeouts::default(), port)?;
    let config = Config {
        dir: state.clone(),
        // The running binary, also after an upgrade replaced its file.
        helper: PathBuf::from("/proc/self/exe"),
        script_limit: SCRIPT_LIMIT,
        roots: certs.certs,
        dialer,
    };
    let secrets = Box::new(SecretService::new(session.clone()));
    let hub = Hub::new(config, secrets, loaded.entries, loaded.problem);

    // Before the first connection, so none takes the route of no network.
    match zbus::Connection::system().await {
        Ok(system) => network::watch(system, hub.clone()).await.context("watch the network")?,
        Err(e) => log::warn!("no system bus, so no network is named: {e}"),
    }

    let relay = Relay::new(hub.clone(), Arc::new(peer::owner), rustix::process::getuid().as_raw());
    tokio::spawn(relay.clone().serve(socket));

    let publisher = Publisher::new(session.clone(), Box::new(Gsettings), std::env::vars().collect());
    let had = match tokio::fs::read(runtime.join(proxy::PORTS)).await {
        Ok(content) => proxy::ports(&content).unwrap_or_else(|| {
            log::warn!("the list of the ports this session had is not one");
            Vec::new()
        }),
        Err(e) if e.kind() == std::io::ErrorKind::NotFound => Vec::new(),
        Err(e) => {
            log::warn!("the ports this session had: {e}");
            Vec::new()
        }
    };
    let publication = Publication::new(publisher, hub.clone(), port, previous, had, runtime);
    let interface = Service::new(hub.clone(), publication.clone());
    let calls = interface.calls();
    session.object_server().at(service::PATH, interface).await?;
    publication.start().await;
    let announced = session.object_server().interface::<_, Service>(service::PATH).await?;
    tokio::spawn(service::announce(announced, hub, publication.clone()));
    session.request_name(service::NAME).await?;
    let stored = state.clone();
    tokio::task::spawn_blocking(move || file::replace(&stored, "port", port.to_string().as_bytes(), 0o600))
        .await?
        .logged("remember the port");
    log::info!("serving {} on 127.0.0.1:{port}", service::NAME);

    let mut tick = tokio::time::interval(IDLE_CHECK);
    loop {
        tokio::select! {
            () = shutdown.cancelled() => {
                if tokio::time::timeout(END_LIMIT, publication.end()).await.is_err() {
                    log::warn!("the session did not take the address back in time");
                }
                return Ok(());
            }
            _ = tick.tick() => {
                if calls.quiet(IDLE_EXIT) && publication.address().is_empty() && relay.open() == 0 {
                    log::info!("idle; exiting");
                    return Ok(());
                }
            }
        }
    }
}
