//! Agent broker: routes client calls to desktop providers and answers state queries from its cache.

mod access;
mod agents;
mod client;
mod desktop;
pub mod front;
mod history;
pub mod idl;
mod input;
mod look;
mod marks;
mod pictures;
mod proto;
mod provider;
mod reach;
mod registry;
mod rules;

use std::io;
use std::path::PathBuf;
use std::sync::Arc;

use tokio::net::UnixListener;
use tokio::sync::watch;

pub use proto::MAX_LINE;
pub use rules::state_dir;

pub struct Broker {
    shared: Arc<registry::Shared>,
}

impl Broker {
    /// `shells`: programs that may answer for the user besides the installed shell. `dir` keeps the rules and history.
    pub fn new(shells: Vec<PathBuf>, dir: PathBuf) -> Self {
        Self { shared: Arc::new(registry::Shared::new(agents::Agents::new(shells, dir))) }
    }

    /// A counter that grows on each registry or state change.
    pub fn changes(&self) -> watch::Receiver<u64> {
        self.shared.subscribe()
    }

    /// Serves clients on `listener` and links to the provider sockets in `runtime_dir`.
    pub async fn run(self, listener: UnixListener, runtime_dir: PathBuf) -> io::Result<()> {
        self.run_until(listener, runtime_dir, std::future::pending()).await
    }

    pub async fn run_until(
        self,
        listener: UnixListener,
        runtime_dir: PathBuf,
        shutdown: impl Future<Output = ()>,
    ) -> io::Result<()> {
        self.shared.agents.load();
        let result = tokio::select! {
            () = agents::wake_shell(&self.shared) => Ok(()),
            () = marks::run(&self.shared) => Ok(()),
            result = client::serve(Arc::clone(&self.shared), listener, runtime_dir.clone().into()) => result,
            result = provider::watch(Arc::clone(&self.shared), runtime_dir) => result,
            () = shutdown => Ok(()),
        };
        self.shared.agents.drained().await;
        self.shared.agents.history.close();
        result
    }
}
