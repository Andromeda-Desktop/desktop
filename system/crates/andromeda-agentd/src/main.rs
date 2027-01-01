use std::os::fd::AsFd;
use std::os::unix::net::UnixListener;
use std::path::{Path, PathBuf};

use andromeda_agentd::{Broker, front, state_dir};
use anyhow::{Context, bail};

fn main() -> anyhow::Result<()> {
    andromeda_rt::crash::init("andromeda-agent-broker");
    let args: Vec<String> = std::env::args().skip(1).collect();
    let dir = PathBuf::from(std::env::var_os("XDG_RUNTIME_DIR").context("XDG_RUNTIME_DIR is not set")?);
    if let Some((command, rest)) = args.split_first() {
        let socket = dir.join("andromeda-agentd.sock");
        // Not `andromeda_rt::run`: its signal handlers would keep an interrupted client alive.
        let code = andromeda_rt::runtime(2)?.block_on(front::run(command, rest, &socket));
        // A read of stdin that still waits would hold up the end of the runtime's threads.
        std::process::exit(code);
    }
    let listener = listener(&dir)?;
    listener.set_nonblocking(true)?;
    andromeda_rt::run(andromeda_rt::BLOCKING_THREADS, |shutdown| async move {
        let listener = tokio::net::UnixListener::from_std(listener)?;
        let shells = std::env::var_os("ANDROMEDA_AGENT_SHELL");
        let shells = shells.iter().flat_map(std::env::split_paths).collect();
        Ok(Broker::new(shells, state_dir()?).run_until(listener, dir, shutdown.cancelled()).await?)
    })
}

fn listener(dir: &Path) -> anyhow::Result<UnixListener> {
    // Socket activation passes the socket as stdin (StandardInput=socket): taking LISTEN_FDS fd 3 needs unsafe code.
    let stdin = std::io::stdin();
    if rustix::net::sockopt::socket_acceptconn(&stdin).unwrap_or(false) {
        return Ok(UnixListener::from(stdin.as_fd().try_clone_to_owned()?));
    }
    let path = dir.join("andromeda-agentd.sock");
    if std::os::unix::net::UnixStream::connect(&path).is_ok() {
        bail!("another broker listens on {}", path.display());
    }
    let _ = std::fs::remove_file(&path);
    UnixListener::bind(&path).with_context(|| format!("bind {}", path.display()))
}
