//! `org.andromeda.UpdateHelper1.Apps`: installs and removes one app of the distribution for the app store. The caller
//! names an app by its `AppStream` id; the package comes from the distribution's own catalogue, so no call can name any
//! other package. The other way in is a Debian package that a person downloaded: the caller hands over the open file with
//! the hash of what the person saw, and only a package that came this way can be removed by its name. The administrator's
//! password each time, and one change of the system at a time.

use std::collections::HashMap;
use std::path::Path;
use std::rc::Rc;
use std::sync::atomic::{AtomicBool, AtomicU64, Ordering};
use std::sync::{Arc, Mutex};
use std::time::Duration;

use anyhow::Result;
use zbus::message::Header;
use zbus::object_server::SignalEmitter;
use zbus::{Connection, interface};

use andromeda_rt::logged::Logged;

use crate::guard;
use crate::helper::{CallError, Helper, LoginProxy, authorize_for};
use crate::named::{self, Named};
use crate::transaction;

pub const PATH: &str = "/org/andromeda/UpdateHelper1/Apps";
const EMIT_INTERVAL: Duration = Duration::from_millis(100);
/// What Progress calls the install of a downloaded file.
const FILE: &str = "file";

/// The file that the person looked at and agreed to, and what the password question called it.
#[cfg_attr(feature = "arch", allow(dead_code))] // read by the deb installer alone
pub struct Wanted {
    pub sha256: String,
    pub accepted: Vec<String>,
    pub named: Named,
}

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

pub struct Apps {
    helper: Helper,
    asks: Asks,
}

/// The open calls of `InstallFile`, from before the password until the answer.
#[derive(Clone, Default)]
struct Asks(Arc<Mutex<Vec<Ask>>>);

struct Ask {
    /// The caller's name on the bus.
    sender: String,
    /// Known once the bus told it.
    uid: Option<u32>,
    /// The person took it back.
    stop: Arc<AtomicBool>,
}

/// One entry of `Asks`; gone with its call.
struct Asked(Asks, Arc<AtomicBool>);

/// Each has a reader of its file and a question on somebody's screen.
const MAX_ASKS: usize = 4;

impl Asks {
    fn list(&self) -> std::sync::MutexGuard<'_, Vec<Ask>> {
        self.0.lock().unwrap_or_else(std::sync::PoisonError::into_inner)
    }

    fn add(&self, sender: &str) -> Asked {
        let stop = Arc::new(AtomicBool::new(false));
        self.list().push(Ask { sender: sender.to_owned(), uid: None, stop: stop.clone() });
        Asked(self.clone(), stop)
    }

    /// Everything that `sender` asked for, and nothing of anybody else.
    fn stop(&self, sender: &str) {
        self.list().iter().filter(|ask| ask.sender == sender).for_each(|ask| ask.stop.store(true, Ordering::SeqCst));
    }
}

impl Asked {
    /// False when that person has too many open already.
    fn is_of(&self, uid: u32) -> bool {
        let mut list = self.0.list();
        let open = list.iter().filter(|ask| ask.uid == Some(uid)).count();
        if let Some(ask) = list.iter_mut().find(|ask| Arc::ptr_eq(&ask.stop, &self.1)) {
            ask.uid = Some(uid);
        }
        open < MAX_ASKS
    }
}

impl Drop for Asked {
    fn drop(&mut self) {
        self.0.list().retain(|ask| !Arc::ptr_eq(&ask.stop, &self.1));
    }
}

/// One change of the system: what the password question says, and the work.
struct Task {
    action: &'static str,
    message: String,
    /// For whoever wants to shut down meanwhile.
    why: &'static str,
    /// What Progress calls it.
    id: String,
    /// Set when the person takes it back; only the install from a file can be.
    stop: Arc<AtomicBool>,
    work: Work,
}

type Commit<'a> = &'a mut dyn FnMut(&[String]) -> Result<guard::Journal>;
type Work = Box<dyn FnOnce(&Path, &Report, Commit) -> Result<()> + Send>;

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
    pub fn new(helper: Helper) -> Self {
        Self { helper, asks: Asks::default() }
    }

    async fn change(
        &self,
        id: &str,
        install: bool,
        header: &Header<'_>,
        conn: &Connection,
        emitter: &SignalEmitter<'_>,
    ) -> Result<(), CallError> {
        let _call = self.helper.call();
        self.free()?;
        let package = {
            let wanted = id.to_owned();
            let find = move || {
                let apps = andromeda_packages::load(&andromeda_packages::files().0);
                andromeda_packages::Index::new(&apps).package(&wanted).map(ToOwned::to_owned)
            };
            let found = tokio::task::spawn_blocking(find).await.map_err(|e| zbus::fdo::Error::Failed(e.to_string()))?;
            found.ok_or_else(|| failed(&Stop::error("gone", format!("the distribution has no app {id}"))))?
        };
        let verb = if install { "install" } else { "remove" };
        let message = format!("Authentication is required to {verb} {package}");
        let (id, stop) = (id.to_owned(), Arc::default());
        let task = if install {
            let work: Work = Box::new(move |_, report, commit| transaction::install(&package, report, commit));
            Task { action: "org.andromeda.store.install", message, why: "Installing an app", id, stop, work }
        } else {
            let work: Work = Box::new(move |_, _, commit| transaction::remove(&package, commit));
            Task { action: "org.andromeda.store.remove", message, why: "Removing an app", id, stop, work }
        };
        self.run(task, header, conn, emitter).await
    }

    /// Before the password too, so that nobody types it for nothing.
    fn free(&self) -> Result<(), CallError> {
        if self.helper.running.load(Ordering::SeqCst) { Err(failed(&busy())) } else { Ok(()) }
    }

    async fn run(
        &self,
        task: Task,
        header: &Header<'_>,
        conn: &Connection,
        emitter: &SignalEmitter<'_>,
    ) -> Result<(), CallError> {
        self.free()?;
        let details = HashMap::from([("polkit.message", task.message.as_str())]);
        authorize_for(conn, header, task.action, &details, &task.stop).await?;
        if self.helper.running.swap(true, Ordering::SeqCst) {
            return Err(failed(&busy()));
        }
        self.helper.app.store(true, Ordering::SeqCst);
        let turn = Turn(self.helper.running.clone(), self.helper.app.clone());
        let login = LoginProxy::new(conn).await.map_err(zbus::fdo::Error::from)?;
        let inhibitor =
            login.inhibit("shutdown:sleep", "Andromeda", task.why, "block").await.map_err(zbus::fdo::Error::from)?;

        let progress = Arc::new((AtomicU64::new(0), AtomicU64::new(0)));
        let (state_dir, told) = (self.helper.state_dir.clone(), progress.clone());
        let change = task.work;
        let work = tokio::task::spawn_blocking(move || -> Result<()> {
            // Held here: the change goes on when the caller is gone.
            let _held = (turn, inhibitor);
            #[cfg(any(feature = "dnf", feature = "zypper"))]
            let _lock = guard::lock(&state_dir)?;
            let questions = guard::recover(&state_dir, &[])?;
            if !questions.is_empty() {
                return Err(Stop::error("update-first", format!("the last update asks: {}", questions.join("; "))));
            }
            let mut begin = |targets: &[String]| {
                guard::boot_mounted()?;
                guard::begin(&state_dir, targets)
            };
            let report = move |done, total| {
                told.1.store(total, Ordering::Relaxed);
                told.0.store(done, Ordering::Relaxed);
            };
            let answer = change(&state_dir, &(Rc::new(report) as Report), &mut begin);
            // Only a change that was cut off is finished later. One that failed was one app, and the system is as whole as
            // before: a journal of it would try the same install again before every update.
            #[cfg(any(feature = "arch", feature = "apt"))]
            guard::end(&state_dir);
            #[cfg(any(feature = "dnf", feature = "zypper"))]
            guard::settle(
                &state_dir,
                answer.is_ok() || answer.as_ref().is_err_and(transaction::rejected_before_commit),
            );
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
                        Self::progress(emitter, &task.id, now.0, now.1).await.logged("emit Progress");
                    }
                }
            }
        };
        let answer = answer.unwrap_or_else(|e| Err(e.into()));
        log::info!("{}: {}", task.message, answer.as_ref().map_or_else(|e| format!("{e:#}"), |()| "done".to_owned()));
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

    /// Installs the Debian package in `file`, with what it needs. `sha256`: of the file that the person looked at; another
    /// one is refused ("changed"). `accepted`: what the person agreed to, "remove NAME" for each package that goes and
    /// "downgrade" for an older version than the one here; without it the install fails with "conflict". When it fails or
    /// is cancelled, everything is as before, or the reason is "half". Progress names it `file`.
    async fn install_file(
        &self,
        file: zbus::OwnedFd,
        sha256: &str,
        accepted: Vec<String>,
        #[zbus(header)] header: Header<'_>,
        #[zbus(connection)] conn: &Connection,
        #[zbus(signal_emitter)] emitter: SignalEmitter<'_>,
    ) -> Result<(), CallError> {
        let _call = self.helper.call();
        self.free()?;
        let hash = sha256.len() == 64 && sha256.bytes().all(|b| b.is_ascii_hexdigit());
        if !hash || accepted.len() > 256 || accepted.iter().any(|a| a.len() > 256) {
            return Err(zbus::fdo::Error::InvalidArgs("a hash and at most 256 answers".into()).into());
        }
        // Before the first wait: a cancel can come right behind.
        let asked = self.asks.add(header.sender().map_or("", |sender| sender.as_str()));
        if !asked.is_of(andromeda_rt::bus::caller(conn, &header).await?.uid) {
            return Err(failed(&busy()));
        }
        let (stop, stopped, sha256) = (asked.1.clone(), asked.1.clone(), sha256.to_ascii_lowercase());
        let file = std::fs::File::from(std::os::fd::OwnedFd::from(file));
        let named = named::of(&file).await.map_err(|e| failed(&e))?;
        let message = format!("Authentication is required to install {} {} from a file", named.package, named.version);
        let wanted = Wanted { sha256, accepted, named };
        let work: Work = Box::new(move |state_dir, report, commit| {
            transaction::file::install(file, &wanted, state_dir, &stopped, report, commit)
        });
        let action = "org.andromeda.store.install-file";
        let task = Task { action, message, why: "Installing an app", id: FILE.to_owned(), stop, work };
        self.run(task, &header, conn, &emitter).await
    }

    /// Takes back the install of `InstallFile` that the caller asked for. Its call then fails with "cancelled", once
    /// everything is as before.
    #[allow(clippy::needless_pass_by_value)] // zbus hands the header by value
    fn cancel_file(&self, #[zbus(header)] header: Header<'_>) {
        let _call = self.helper.call();
        if let Some(sender) = header.sender() {
            self.asks.stop(sender);
        }
    }

    /// Removes a package that came with `InstallFile`, its settings, and what came with it and nothing else needs.
    async fn remove_file(
        &self,
        package: &str,
        #[zbus(header)] header: Header<'_>,
        #[zbus(connection)] conn: &Connection,
        #[zbus(signal_emitter)] emitter: SignalEmitter<'_>,
    ) -> Result<(), CallError> {
        let _call = self.helper.call();
        self.free()?;
        let folder = self.helper.state_dir.join("files");
        if andromeda_packages::files::Record::get(&folder, package).is_none() {
            return Err(failed(&Stop::error("gone", format!("{package} did not come from a file"))));
        }
        let name = package.to_owned();
        let work: Work = Box::new(move |state_dir, _, commit| transaction::file::remove(&name, state_dir, commit));
        let message = format!("Authentication is required to remove {package}");
        let (id, stop) = (FILE.to_owned(), Arc::default());
        let task = Task { action: "org.andromeda.store.remove", message, why: "Removing an app", id, stop, work };
        self.run(task, &header, conn, &emitter).await
    }

    /// Bytes of the running install that are here, and in all.
    #[zbus(signal)]
    async fn progress(emitter: &SignalEmitter<'_>, id: &str, done: u64, total: u64) -> zbus::Result<()>;
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_caller_takes_back_only_what_it_asked_for() {
        let asks = Asks::default();
        let stopped = |asked: &Asked| asked.1.load(Ordering::SeqCst);
        let (mine, other) = (asks.add(":1.7"), asks.add(":1.8"));
        asks.stop(":1.8");
        assert!(stopped(&other) && !stopped(&mine));
        // Nor does somebody's later question put an end to a cancel, or take its place.
        let again = asks.add(":1.8");
        assert!(stopped(&other) && !stopped(&again));
        asks.stop(":1.7");
        assert!(stopped(&mine) && !stopped(&again));
        drop((mine, other, again));
        assert!(asks.list().is_empty());
    }

    #[test]
    fn one_person_can_have_only_so_many_open() {
        let asks = Asks::default();
        let held: Vec<Asked> = (0..MAX_ASKS).map(|n| asks.add(&format!(":1.{n}"))).collect();
        assert!(held.iter().all(|asked| asked.is_of(1000)));
        let more = asks.add(":1.90");
        assert!(!more.is_of(1000));
        assert!(asks.add(":1.91").is_of(1001));
        drop((held, more));
        assert!(asks.add(":1.92").is_of(1000));
    }
}
