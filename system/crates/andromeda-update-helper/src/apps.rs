//! `org.andromeda.UpdateHelper1.Apps`: installs and removes one app of the distribution for the app store. The caller
//! names an app by its `AppStream` id; the package comes from the distribution's own catalogue, so no call can name any
//! other package. The administrator's password each time, and one change of the system at a time.

use std::collections::HashMap;
use std::rc::Rc;
use std::sync::Arc;
use std::sync::atomic::{AtomicBool, AtomicU64, Ordering};
use std::time::Duration;

use anyhow::Result;
use zbus::message::Header;
use zbus::object_server::SignalEmitter;
use zbus::{Connection, interface};

use andromeda_rt::logged::Logged;

use crate::guard;
use crate::helper::{CallError, Helper, LoginProxy, authorize_for};
use crate::transaction;

pub const PATH: &str = "/org/andromeda/UpdateHelper1/Apps";
const EMIT_INTERVAL: Duration = Duration::from_millis(100);

/// (bytes here, bytes in all) of the download.
pub type Report = Rc<dyn Fn(u64, u64)>;

/// Why a change did not happen, as a word for the store and the tool's own message.
#[derive(Debug)]
pub struct Stop(&'static str, String);

impl Stop {
    pub fn error(reason: &'static str, message: impl Into<String>) -> anyhow::Error {
        anyhow::Error::new(Self(reason, message.into()))
    }
}

impl std::fmt::Display for Stop {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        f.write_str(&self.1)
    }
}

impl std::error::Error for Stop {}

pub fn reason_of(e: &anyhow::Error) -> &'static str {
    e.downcast_ref::<Stop>().map_or("other", |stop| stop.0)
}

/// "reason: message", as org.andromeda.Store1 writes its own.
fn failed(e: &anyhow::Error) -> CallError {
    zbus::fdo::Error::Failed(format!("{}: {e:#}", reason_of(e))).into()
}

pub struct Apps(pub Helper);

/// Gives the turn back also when the call is dropped.
struct Turn(Arc<AtomicBool>, Arc<AtomicBool>);

impl Drop for Turn {
    fn drop(&mut self) {
        self.1.store(false, Ordering::SeqCst);
        self.0.store(false, Ordering::SeqCst);
    }
}

fn busy() -> anyhow::Error {
    Stop::error("busy", "another change of the system runs")
}

impl Apps {
    async fn change(
        &self,
        id: &str,
        install: bool,
        header: &Header<'_>,
        conn: &Connection,
        emitter: &SignalEmitter<'_>,
    ) -> Result<(), CallError> {
        self.0.touch();
        // Before the password too, so that nobody types it for nothing.
        if self.0.running.load(Ordering::SeqCst) {
            return Err(failed(&busy()));
        }
        let package = {
            let wanted = id.to_owned();
            let find = move || {
                let apps = andromeda_packages::load(&andromeda_packages::files().0);
                andromeda_packages::Index::new(&apps).package(&wanted).map(ToOwned::to_owned)
            };
            let found = tokio::task::spawn_blocking(find).await.map_err(|e| zbus::fdo::Error::Failed(e.to_string()))?;
            found.ok_or_else(|| failed(&Stop::error("gone", format!("the distribution has no app {id}"))))?
        };
        let (action, verb) = if install { ("install", "install") } else { ("remove", "remove") };
        let message = format!("Authentication is required to {verb} {package}");
        let details = HashMap::from([("polkit.message", message.as_str())]);
        authorize_for(conn, header, &format!("org.andromeda.store.{action}"), &details).await?;
        if self.0.running.swap(true, Ordering::SeqCst) {
            return Err(failed(&busy()));
        }
        self.0.app.store(true, Ordering::SeqCst);
        let turn = Turn(self.0.running.clone(), self.0.app.clone());
        let login = LoginProxy::new(conn).await.map_err(zbus::fdo::Error::from)?;
        let why = if install { "Installing an app" } else { "Removing an app" };
        let inhibitor =
            login.inhibit("shutdown:sleep", "Andromeda", why, "block").await.map_err(zbus::fdo::Error::from)?;

        let progress = Arc::new((AtomicU64::new(0), AtomicU64::new(0)));
        let (state_dir, name, told) = (self.0.state_dir.clone(), package.clone(), progress.clone());
        let work = tokio::task::spawn_blocking(move || -> Result<()> {
            // Held here: the change goes on when the caller is gone.
            let _held = (turn, inhibitor);
            guard::recover(&state_dir)?;
            let mut begin = |targets: &[String]| {
                guard::boot_mounted()?;
                guard::begin(&state_dir, targets)
            };
            let answer = if install {
                let report = move |done, total| {
                    told.1.store(total, Ordering::Relaxed);
                    told.0.store(done, Ordering::Relaxed);
                };
                transaction::install(&name, &(Rc::new(report) as Report), &mut begin)
            } else {
                transaction::remove(&name, &mut begin)
            };
            // Only a change that was cut off is finished later. One that failed was one app, and the system is as whole as
            // before: a journal of it would try the same install again before every update.
            guard::end(&state_dir);
            answer
        });
        tokio::pin!(work);
        let mut tick = tokio::time::interval(EMIT_INTERVAL);
        let mut last = (0, 0);
        let answer = loop {
            tokio::select! {
                answer = &mut work => break answer,
                _ = tick.tick() => {
                    let now = (progress.0.load(Ordering::Relaxed), progress.1.load(Ordering::Relaxed));
                    if now != last {
                        last = now;
                        Self::progress(emitter, id, now.0, now.1).await.logged("emit Progress");
                    }
                }
            }
        };
        self.0.touch();
        let answer = answer.unwrap_or_else(|e| Err(e.into()));
        log::info!("{verb} {package}: {}", answer.as_ref().map_or_else(|e| format!("{e:#}"), |()| "done".to_owned()));
        answer.map_err(|e| failed(&e))
    }
}

#[interface(name = "org.andromeda.UpdateHelper1.Apps")]
impl Apps {
    /// Installs the app from the distribution's own packages, with what it needs, and returns when it is here. It never
    /// removes or replaces anything. An error says "reason: message" (org.andromeda.Store1.xml has the reasons), and is
    /// `org.freedesktop.PolicyKit1.Error.Cancelled` when the password was not given.
    async fn install(
        &self,
        id: &str,
        #[zbus(header)] header: Header<'_>,
        #[zbus(connection)] conn: &Connection,
        #[zbus(signal_emitter)] emitter: SignalEmitter<'_>,
    ) -> Result<(), CallError> {
        self.change(id, true, &header, conn, &emitter).await
    }

    /// Removes the app and what only it needed. Refused when other software needs it.
    async fn remove(
        &self,
        id: &str,
        #[zbus(header)] header: Header<'_>,
        #[zbus(connection)] conn: &Connection,
        #[zbus(signal_emitter)] emitter: SignalEmitter<'_>,
    ) -> Result<(), CallError> {
        self.change(id, false, &header, conn, &emitter).await
    }

    /// Bytes of the running install that are here, and in all.
    #[zbus(signal)]
    async fn progress(emitter: &SignalEmitter<'_>, id: &str, done: u64, total: u64) -> zbus::Result<()>;
}
