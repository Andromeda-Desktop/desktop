//! `org.andromeda.UpdateHelper1` on the system bus: a closed set of root actions for the Software Update page, each
//! behind its own polkit action (`auth_admin` every time for upgrades). Arguments are bounded; no commands from the
//! caller, and package names only in `Install`, where each must be a package of a sync database.

use std::collections::HashMap;
use std::path::{Path, PathBuf};
use std::sync::Arc;
use std::sync::atomic::{AtomicBool, AtomicU64, AtomicUsize, Ordering};
use std::time::{Duration, Instant};

use andromeda_update::{news, repo::Channel};
use zbus::message::Header;
use zbus::object_server::SignalEmitter;
use zbus::{Connection, interface};
use zbus_polkit::policykit1::{AuthorityProxy, CheckAuthorizationFlags, Subject};

use crate::apps::reason_of;
use crate::snapshot;
use crate::transaction::{self, Event, Scope};
use crate::{guard, migrations};
use andromeda_rt::logged::Logged;
use andromeda_rt::proxy::Relay;

pub const PATH: &str = "/org/andromeda/UpdateHelper1";

#[derive(Clone)]
pub struct Helper {
    pub state_dir: PathBuf,
    /// A change of the system runs; one at a time.
    pub running: Arc<AtomicBool>,
    /// A preview runs; one at a time. It needs no password and changes nothing, so it never stands in the way of a change.
    previewing: Arc<AtomicBool>,
    /// The change has no upgrade progress to report.
    quiet: Arc<AtomicBool>,
    /// Calls without an answer yet: a password prompt can stay open for as long as the user needs.
    calls: Arc<AtomicUsize>,
    /// Seconds since start when a call last began or ended, for the idle exit.
    last_call: Arc<AtomicU64>,
    started: Instant,
}

/// One upgrade that was asked for.
struct Request {
    scope: Scope,
    add: Vec<String>,
    dry_run: bool,
    accepted: Vec<String>,
    /// Whose proxy relay its downloads go through, when that person has one.
    user: Option<u32>,
}

/// One open call, or the result of a run that is still to be told.
pub struct Call(Helper);

pub struct QuietChange(Helper);

impl Drop for QuietChange {
    fn drop(&mut self) {
        self.0.quiet.store(false, Ordering::SeqCst);
        self.0.running.store(false, Ordering::SeqCst);
    }
}

impl Drop for Call {
    fn drop(&mut self) {
        self.0.touch();
        self.0.calls.fetch_sub(1, Ordering::SeqCst);
    }
}

#[zbus::proxy(
    interface = "org.freedesktop.login1.Manager",
    default_service = "org.freedesktop.login1",
    default_path = "/org/freedesktop/login1"
)]
pub trait Login {
    fn inhibit(&self, what: &str, who: &str, why: &str, mode: &str) -> zbus::Result<zbus::OwnedFd>;
    fn list_sessions(&self) -> zbus::Result<Vec<(String, u32, String, String, zbus::OwnedObjectPath)>>;
}

#[zbus::proxy(
    interface = "org.freedesktop.systemd1.Manager",
    default_service = "org.freedesktop.systemd1",
    default_path = "/org/freedesktop/systemd1"
)]
trait Systemd {
    fn start_unit(&self, name: &str, mode: &str) -> zbus::Result<zbus::OwnedObjectPath>;
    fn stop_unit(&self, name: &str, mode: &str) -> zbus::Result<zbus::OwnedObjectPath>;
}

const TONIGHT_TIMER: &str = "andromeda-update-tonight.timer";

/// The 02:00 timer wakes the machine, so it runs only while an update is scheduled.
async fn set_tonight_timer(conn: &Connection, on: bool) {
    let result = match SystemdProxy::new(conn).await {
        Ok(systemd) if on => systemd.start_unit(TONIGHT_TIMER, "replace").await.map(drop),
        Ok(systemd) => systemd.stop_unit(TONIGHT_TIMER, "replace").await.map(drop),
        Err(e) => Err(e),
    };
    if let Err(e) = result {
        log::warn!("tonight: cannot {} {TONIGHT_TIMER}: {e}", if on { "start" } else { "stop" });
    }
}

fn now_secs() -> i64 {
    std::time::SystemTime::now()
        .duration_since(std::time::UNIX_EPOCH)
        .map_or(0, |d| i64::try_from(d.as_secs()).unwrap_or(i64::MAX))
}

const TONIGHT_MAX_AGE: i64 = 24 * 3600;

/// How often a question for the password looks whether it was taken back.
const LOOK: Duration = Duration::from_millis(100);
const MAX_QUESTIONS: usize = 256;
const MAX_QUESTION: usize = 4096;

const MAX_PACKAGES: usize = 500;
const MAX_PACKAGE_NAME: usize = 128;
/// How many of them the password question names.
const NAMED: usize = 5;

/// A pacman package name, so never an option, a path, a URL or a `repository/name`.
fn package_name(name: &str) -> bool {
    (1..=MAX_PACKAGE_NAME).contains(&name.len())
        && !name.starts_with(['-', '.'])
        && name.bytes().all(|b| b.is_ascii_lowercase() || b.is_ascii_digit() || b"@._+-".contains(&b))
}

fn check_packages(packages: &[String]) -> zbus::fdo::Result<()> {
    if !transaction::INSTALLS {
        return Err(zbus::fdo::Error::NotSupported("installing apps is not supported on this system".into()));
    }
    if packages.is_empty() || packages.len() > MAX_PACKAGES || !packages.iter().all(|p| package_name(p)) {
        return Err(zbus::fdo::Error::InvalidArgs("packages: 1 to 500 package names".into()));
    }
    Ok(())
}

/// The question names what comes: `packages` passed `check_packages`.
fn install_message(packages: &[String]) -> String {
    let (told, more) = packages.split_at(packages.len().min(NAMED));
    let more = if more.is_empty() { String::new() } else { format!(" and {} more", more.len()) };
    format!("Authentication is required to install {}{more}, and update the system", told.join(", "))
}

fn questions_bounded(questions: &[String]) -> bool {
    questions.len() <= MAX_QUESTIONS && questions.iter().all(|q| q.len() <= MAX_QUESTION)
}

/// The user's "yes" to `question`: it is one of the `accepted` questions they saw.
pub fn accepts(accepted: &[String], question: &str) -> bool {
    accepted.iter().any(|a| a == question)
}

/// A run may commit when the user accepted every question it asked (at prepare or at commit); a run that asks
/// nothing may too.
pub fn consented(questions: &[String], accepted: &[String]) -> bool {
    questions.iter().all(|q| accepts(accepted, q))
}

#[zbus::proxy(interface = "org.freedesktop.login1.Session", default_service = "org.freedesktop.login1")]
trait Session {
    #[zbus(property)]
    fn locked_hint(&self) -> zbus::Result<bool>;
    #[zbus(property, name = "Type")]
    fn kind(&self) -> zbus::Result<String>;
    #[zbus(property)]
    fn class(&self) -> zbus::Result<String>;
    #[zbus(property)]
    fn state(&self) -> zbus::Result<String>;
}

/// True when every open graphical user session is locked (the greeter, closing sessions and none at all count as
/// locked: nobody's work is open there).
async fn all_sessions_locked(conn: &Connection) -> bool {
    let Ok(login) = LoginProxy::new(conn).await else { return false };
    let Ok(sessions) = login.list_sessions().await else { return false };
    for (_, _, _, _, path) in sessions {
        let Ok(session) = SessionProxy::builder(conn).path(path).build().await else { return false };
        let graphical = matches!(session.kind().await.as_deref(), Ok("wayland" | "x11"));
        let user = session.class().await.is_ok_and(|c| c == "user");
        let closing = session.state().await.is_ok_and(|st| st == "closing");
        if graphical && user && !closing && !session.locked_hint().await.unwrap_or(false) {
            return false;
        }
    }
    true
}

/// The machine runs on its battery, as systemd's `ConditionACPower=` tells it: a battery that is not a mouse's or a
/// headset's discharges and no supply is online.
fn on_battery(power_supply: &Path) -> bool {
    let read = |dir: &Path, name: &str| std::fs::read_to_string(dir.join(name)).unwrap_or_default().trim().to_owned();
    let Ok(entries) = std::fs::read_dir(power_supply) else { return false };
    let mut discharging = false;
    for dir in entries.flatten().map(|e| e.path()) {
        if read(&dir, "scope") == "Device" {
            continue;
        }
        if read(&dir, "type") == "Battery" {
            discharging |= read(&dir, "status") == "Discharging";
        } else if read(&dir, "online") == "1" {
            return false;
        }
    }
    discharging
}

/// A call's failure: a dismissed polkit prompt is `org.freedesktop.PolicyKit1.Error.Cancelled`, which callers tell
/// apart from a refusal (`AccessDenied`).
#[derive(Debug)]
pub enum CallError {
    Fdo(zbus::fdo::Error),
    Cancelled,
}

const CANCELLED: &str = "org.freedesktop.PolicyKit1.Error.Cancelled";
const CANCELLED_TEXT: &str = "The authorization prompt was dismissed.";

impl From<zbus::fdo::Error> for CallError {
    fn from(error: zbus::fdo::Error) -> Self {
        Self::Fdo(error)
    }
}

impl std::fmt::Display for CallError {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        match self {
            Self::Fdo(error) => error.fmt(f),
            Self::Cancelled => f.write_str(CANCELLED_TEXT),
        }
    }
}

impl std::error::Error for CallError {}

impl zbus::DBusError for CallError {
    fn create_reply(&self, call: &Header<'_>) -> zbus::Result<zbus::Message> {
        match self {
            Self::Fdo(error) => error.create_reply(call),
            Self::Cancelled => zbus::Message::error(call, self.name()).build(&CANCELLED_TEXT),
        }
    }

    fn name(&self) -> zbus::names::ErrorName<'_> {
        match self {
            Self::Fdo(error) => error.name(),
            Self::Cancelled => zbus::names::ErrorName::from_static_str_unchecked(CANCELLED),
        }
    }

    fn description(&self) -> Option<&str> {
        match self {
            Self::Fdo(error) => error.description(),
            Self::Cancelled => Some(CANCELLED_TEXT),
        }
    }
}

async fn authorize(conn: &Connection, header: &Header<'_>, action: &str) -> Result<(), CallError> {
    authorize_for(conn, header, action, &HashMap::new(), &AtomicBool::new(false)).await
}

/// With details for polkit: "polkit.message" takes the place of the action's own message.
///
/// `stop` takes the question back, off the screen too, when it is set meanwhile.
pub async fn authorize_for(
    conn: &Connection,
    header: &Header<'_>,
    action: &str,
    details: &HashMap<&str, &str>,
    stop: &AtomicBool,
) -> Result<(), CallError> {
    /// polkit takes a question back by a name of its asker's own.
    static QUESTIONS: AtomicU64 = AtomicU64::new(0);
    let subject = Subject::new_for_message_header(header).map_err(|e| zbus::fdo::Error::Failed(e.to_string()))?;
    let authority = AuthorityProxy::new(conn).await.map_err(zbus::fdo::Error::from)?;
    let question = format!("andromeda-{}", QUESTIONS.fetch_add(1, Ordering::Relaxed));
    let flags = CheckAuthorizationFlags::ALLOW_USER_INTERACTION;
    let answer = authority.check_authorization(&subject, action, details, flags, &question);
    tokio::pin!(answer);
    let mut look = tokio::time::interval(LOOK);
    let result = loop {
        tokio::select! {
            result = &mut answer => break result.map_err(zbus::fdo::Error::from)?,
            _ = look.tick() => {
                if stop.load(Ordering::SeqCst) {
                    authority.cancel_check_authorization(&question).await.logged("take the question back");
                    return Err(CallError::Cancelled);
                }
            }
        }
    };
    verdict(result.is_authorized, &result.details, action)
}

/// Polkit marks a dismissed prompt in the details; a bare refusal is not a cancellation.
fn verdict(authorized: bool, details: &HashMap<String, String>, action: &str) -> Result<(), CallError> {
    if authorized {
        Ok(())
    } else if details.get("polkit.dismissed").is_some_and(|value| !value.is_empty()) {
        Err(CallError::Cancelled)
    } else {
        Err(zbus::fdo::Error::AccessDenied(format!("not authorized: {action}")).into())
    }
}

/// A preview can run beside an update, whose `Finished` the others wait for.
fn only_to_caller<'a>(emitter: SignalEmitter<'a>, header: &Header<'_>) -> SignalEmitter<'a> {
    match header.sender() {
        Some(sender) => emitter.set_destination(sender.to_owned().into()),
        None => emitter,
    }
}

/// What a run adds to its transaction: the targets of an interrupted update that cannot be repaired as it was. The full
/// update installs them again from fresh databases, so nothing stays half upgraded; any other run waits for it.
fn taken_over(repair: anyhow::Result<()>, scope: Scope, state_dir: &Path) -> anyhow::Result<Vec<String>> {
    let Err(e) = repair else { return Ok(Vec::new()) };
    if reason_of(&e) != "update-first" {
        return Err(e);
    }
    if scope == Scope::Andromeda {
        return Err(e.context(transaction::NEEDS_SYSTEM));
    }
    log::warn!("{e:#}: the full update installs its packages again");
    Ok(guard::targets(state_dir)?.into_iter().filter(|line| !line.starts_with('-')).collect())
}

/// What `Finished` says of a run that ended without an error of its own: (ok, message, targets, questions).
/// `consent`: it had answers to an earlier run's questions.
fn told(
    outcome: transaction::Outcome,
    migrated: anyhow::Result<()>,
    dry_run: bool,
    consent: bool,
) -> (bool, String, Vec<String>, Vec<String>) {
    let transaction::Outcome { targets, questions, committed } = outcome;
    if !committed && !questions.is_empty() {
        // The next run tries the scripts again and tells then.
        if let Err(e) = migrated {
            log::warn!("{e:#}");
        }
        let message = if consent { "the plan changed: nothing was changed" } else { "needs a choice" };
        return (false, message.to_owned(), targets, questions);
    }
    let (ok, message) = match migrated {
        Err(e) => (false, format!("updated, but {e:#}")),
        Ok(()) if committed => (true, "updated".to_owned()),
        // A preview, or nothing to update.
        Ok(()) if dry_run || targets.is_empty() => (true, "nothing committed".to_owned()),
        Ok(()) => (false, "nothing was committed".to_owned()),
    };
    (ok, message, targets, Vec::new())
}

impl Helper {
    pub fn new(state_dir: PathBuf) -> Self {
        Self {
            state_dir,
            running: Arc::default(),
            previewing: Arc::default(),
            quiet: Arc::default(),
            calls: Arc::default(),
            last_call: Arc::default(),
            started: Instant::now(),
        }
    }

    /// After authorization: the news gate, the inhibitor, then the transaction on its own thread.
    async fn start(&self, request: Request, conn: &Connection, emitter: SignalEmitter<'_>) -> zbus::fdo::Result<()> {
        let Request { scope, mut add, dry_run, accepted, user } = request;
        let relay = user.and_then(Relay::of);
        // The Arch news is about Arch packages; an Andromeda-only update is not gated by it.
        if !dry_run && scope == Scope::All {
            self.news_gate(relay.clone()).await?;
        }
        self.refuse_if_running()?;
        // An upgrade never runs without the inhibitor: a power-off mid-transaction can break the system.
        let inhibitor = if dry_run {
            None
        } else {
            let login = LoginProxy::new(conn).await?;
            Some(login.inhibit("shutdown:sleep", "Andromeda", "Updating the system", "block").await?)
        };
        let turn = if dry_run { &self.previewing } else { &self.running };
        if turn.swap(true, Ordering::SeqCst) {
            let what = if dry_run { "a preview" } else { "an update" };
            return Err(zbus::fdo::Error::Failed(format!("{what} already runs")));
        }
        if !dry_run {
            self.running_changed(&emitter).await.logged("emit running_changed");
        }
        let (tx, mut rx) = tokio::sync::mpsc::unbounded_channel();
        let state_dir = self.state_dir.clone();
        let runtime = tokio::runtime::Handle::current();
        let snapper_conn = conn.clone();
        let consent = !accepted.is_empty();
        let work = tokio::task::spawn_blocking(move || -> anyhow::Result<_> {
            // The pre snapshot is taken only once the transaction is sure to commit.
            let mut pre = None;
            if !dry_run {
                match guard::recover(&state_dir, &accepted, relay.as_ref()) {
                    Ok(questions) if questions.is_empty() => {}
                    Ok(questions) => {
                        let asks = transaction::Outcome { targets: Vec::new(), questions, committed: false };
                        return Ok((asks, Ok(Vec::new())));
                    }
                    Err(e) => add.extend(taken_over(Err(e), scope, &state_dir)?),
                }
            }
            let outcome = transaction::upgrade(scope, &add, dry_run, &accepted, relay.as_ref(), &tx, &mut |targets| {
                guard::boot_mounted()?;
                pre = runtime
                    .block_on(snapshot::pre(&snapper_conn))
                    .map_err(|e| anyhow::anyhow!("the snapshot before the update failed: {e}"))?;
                guard::begin(&state_dir, targets)
            });
            if !dry_run {
                // With nothing to install and nothing asked, the system is up to date.
                let done = |o: &transaction::Outcome| o.committed || (o.targets.is_empty() && o.questions.is_empty());
                guard::settle(&state_dir, outcome.as_ref().is_ok_and(done));
            }
            if let Some(pre) = pre {
                runtime.block_on(snapshot::post(&snapper_conn, pre));
            }
            // Also after a failed or empty transaction: scripts a partial commit or a plain pacman run brought in.
            let migrated = if dry_run {
                Ok(Vec::new())
            } else {
                migrations::run(std::path::Path::new(migrations::DIR), &state_dir, true)
            };
            Ok((outcome?, migrated))
        });
        let (this, turn) = (self.clone(), turn.clone());
        let call = self.call();
        let emitter = emitter.to_owned();
        tokio::spawn(async move {
            while let Some(event) = rx.recv().await {
                match event {
                    Event::Progress(stage, percent, package) => {
                        Self::progress(&emitter, &stage, percent, &package).await.logged("emit Progress");
                    }
                    #[cfg(feature = "arch")]
                    Event::NotFound(names) => {
                        Self::not_found(&emitter, names).await.logged("emit NotFound");
                    }
                }
            }
            let (ok, message, targets, questions) = match work.await {
                Ok(Ok((outcome, migrated))) => told(outcome, migrated.map(drop), dry_run, consent),
                Ok(Err(e)) => (false, format!("{e:#}"), Vec::new(), Vec::new()),
                Err(e) => (false, e.to_string(), Vec::new(), Vec::new()),
            };
            log::info!("upgrade (dry run {dry_run}): {message}");
            drop(inhibitor);
            turn.store(false, Ordering::SeqCst);
            if !dry_run {
                this.running_changed(&emitter).await.logged("emit running_changed");
            }
            Self::finished(&emitter, ok, &message, targets, questions, scope == Scope::Andromeda)
                .await
                .logged("emit Finished");
            drop(call);
        });
        Ok(())
    }

    /// Checked before polkit too, so a second request fails without a password prompt.
    fn refuse_if_running(&self) -> zbus::fdo::Result<()> {
        if self.running.load(Ordering::SeqCst) {
            return Err(zbus::fdo::Error::Failed("an update already runs".into()));
        }
        Ok(())
    }

    fn tonight_file(&self) -> PathBuf {
        self.state_dir.join("tonight")
    }

    /// When tonight's run was scheduled (unix seconds), if it was, and by whom. A token of an earlier release names
    /// nobody.
    async fn tonight_token(&self) -> Option<(i64, Option<u32>)> {
        let text = match tokio::fs::read_to_string(self.tonight_file()).await {
            Ok(text) => text,
            Err(e) => {
                if e.kind() != std::io::ErrorKind::NotFound {
                    log::warn!("cannot read the tonight token: {e}");
                }
                return None;
            }
        };
        let mut words = text.split_whitespace();
        Some((words.next()?.parse().ok()?, words.next().and_then(|uid| uid.parse().ok())))
    }

    async fn keep_tonight(&self, scheduled: i64, user: u32) -> std::io::Result<()> {
        tokio::fs::create_dir_all(&self.state_dir).await?;
        tokio::fs::write(self.tonight_file(), format!("{scheduled} {user}")).await
    }

    async fn remove_tonight(&self) {
        if let Err(e) = tokio::fs::remove_file(self.tonight_file()).await
            && e.kind() != std::io::ErrorKind::NotFound
        {
            log::warn!("cannot remove the tonight token: {e}");
        }
    }

    fn touch(&self) {
        self.last_call.store(self.started.elapsed().as_secs(), Ordering::Relaxed);
    }

    pub fn call(&self) -> Call {
        self.touch();
        self.calls.fetch_add(1, Ordering::SeqCst);
        Call(self.clone())
    }

    pub fn quiet_change(&self) -> Option<QuietChange> {
        if self.running.swap(true, Ordering::SeqCst) {
            return None;
        }
        self.quiet.store(true, Ordering::SeqCst);
        Some(QuietChange(self.clone()))
    }

    /// Nothing runs, and nobody has waited or asked for `idle`. A stop of the service waits only for what runs.
    pub fn may_exit(&self, stopping: bool, idle: Duration) -> bool {
        let since_call =
            || self.started.elapsed().saturating_sub(Duration::from_secs(self.last_call.load(Ordering::Relaxed)));
        !self.running.load(Ordering::SeqCst)
            && (stopping || (self.calls.load(Ordering::SeqCst) == 0 && since_call() > idle))
    }

    fn token_file(&self) -> PathBuf {
        self.state_dir.join("news-read")
    }

    async fn read_token(&self) -> i64 {
        read_number(&self.token_file()).await.unwrap_or(0)
    }

    /// Replaced whole: a crash mid-write would leave an empty token, which reads as 0 and refuses upgrades.
    async fn write_token(&self, token: i64) -> std::io::Result<()> {
        let (dir, path) = (self.state_dir.clone(), self.token_file());
        tokio::task::spawn_blocking(move || {
            std::fs::create_dir_all(&dir)?;
            let tmp = dir.join("news-read.new");
            let mut file = std::fs::File::create(&tmp)?;
            std::io::Write::write_all(&mut file, token.to_string().as_bytes())?;
            file.sync_all()?;
            std::fs::rename(&tmp, path)?;
            std::fs::File::open(&dir)?.sync_all()
        })
        .await
        .map_err(std::io::Error::other)?
    }

    /// Unread news blocks an upgrade; so does a feed that cannot be read.
    async fn news_gate(&self, relay: Option<Relay>) -> zbus::fdo::Result<()> {
        if !news::GATES {
            return Ok(());
        }
        let items = tokio::task::spawn_blocking(move || news::fetch(relay.as_ref()))
            .await
            .map_err(|e| zbus::fdo::Error::Failed(e.to_string()))?
            .map_err(|e| zbus::fdo::Error::Failed(format!("Arch news could not be read: {e:#}")))?;
        let unread = news::unread(&items, self.read_token().await);
        if let Some(item) = unread.first() {
            return Err(zbus::fdo::Error::Failed(format!("unread Arch news: {}", item.title)));
        }
        Ok(())
    }
}

#[interface(name = "org.andromeda.UpdateHelper1")]
impl Helper {
    #[zbus(property)]
    fn running(&self) -> bool {
        self.running.load(Ordering::Relaxed) && !self.quiet.load(Ordering::Relaxed)
    }

    /// Changes the Andromeda repository between `early` and `stable` without installing packages.
    async fn set_channel(
        &self,
        channel: &str,
        #[zbus(header)] header: Header<'_>,
        #[zbus(connection)] conn: &Connection,
        #[zbus(signal_emitter)] emitter: SignalEmitter<'_>,
    ) -> Result<(), CallError> {
        let _call = self.call();
        let channel = Channel::parse(channel)
            .ok_or_else(|| zbus::fdo::Error::InvalidArgs("channel must be early or stable".into()))?;
        self.refuse_if_running()?;
        authorize(conn, &header, "org.andromeda.update.set-channel").await?;
        let turn = self.quiet_change().ok_or_else(|| zbus::fdo::Error::Failed("an update already runs".into()))?;
        let relay = if channel == Channel::Stable {
            Relay::of(andromeda_rt::bus::caller(conn, &header).await?.uid)
        } else {
            None
        };
        let changed = tokio::task::spawn_blocking(move || {
            let _turn = turn;
            crate::channel::set(channel, relay.as_ref())
        })
        .await
        .map_err(|e| zbus::fdo::Error::Failed(e.to_string()))?
        .map_err(|e| zbus::fdo::Error::Failed(format!("{e:#}")))?;
        if changed {
            Self::channel_changed(&emitter).await.logged("emit ChannelChanged");
        }
        Ok(())
    }

    #[zbus(signal)]
    async fn channel_changed(emitter: &SignalEmitter<'_>) -> zbus::Result<()>;

    /// Starts a full system upgrade (`dry_run`: list what it would do, from the current databases, change nothing; the
    /// signals go to the caller alone, and `Running` stays as it is).
    /// Returns at once; `Progress` signals follow, then one `Finished`. Refused while unread Arch news exists.
    async fn upgrade(
        &self,
        dry_run: bool,
        #[zbus(header)] header: Header<'_>,
        #[zbus(connection)] conn: &Connection,
        #[zbus(signal_emitter)] emitter: SignalEmitter<'_>,
    ) -> Result<(), CallError> {
        let _call = self.call();
        self.refuse_if_running()?;
        authorize(conn, &header, if dry_run { "org.andromeda.update.preview" } else { "org.andromeda.update.upgrade" })
            .await?;
        let emitter = if dry_run { only_to_caller(emitter, &header) } else { emitter };
        let user = Some(andromeda_rt::bus::caller(conn, &header).await?.uid);
        let request = Request { scope: Scope::All, add: Vec::new(), dry_run, accepted: Vec::new(), user };
        Ok(self.start(request, conn, emitter).await?)
    }

    /// The full system upgrade with `packages` installed by the same transaction; signals and news gate as `Upgrade`.
    /// `questions` is empty on a first run, else the user's "yes" as in `UpgradeAccepting`.
    async fn install(
        &self,
        packages: Vec<String>,
        questions: Vec<String>,
        #[zbus(header)] header: Header<'_>,
        #[zbus(connection)] conn: &Connection,
        #[zbus(signal_emitter)] emitter: SignalEmitter<'_>,
    ) -> Result<(), CallError> {
        let _call = self.call();
        check_packages(&packages)?;
        if !questions_bounded(&questions) {
            return Err(zbus::fdo::Error::InvalidArgs("questions: at most 256, each at most 4096 bytes".into()).into());
        }
        self.refuse_if_running()?;
        let message = install_message(&packages);
        let details = HashMap::from([("polkit.message", message.as_str())]);
        authorize_for(conn, &header, "org.andromeda.update.install", &details, &AtomicBool::new(false)).await?;
        let user = Some(andromeda_rt::bus::caller(conn, &header).await?.uid);
        let request = Request { scope: Scope::All, add: packages, dry_run: false, accepted: questions, user };
        Ok(self.start(request, conn, emitter).await?)
    }

    /// Lists what `Install` would do, from the current databases; changes nothing. Its signals go to the caller alone.
    async fn preview_install(
        &self,
        packages: Vec<String>,
        #[zbus(header)] header: Header<'_>,
        #[zbus(connection)] conn: &Connection,
        #[zbus(signal_emitter)] emitter: SignalEmitter<'_>,
    ) -> Result<(), CallError> {
        let _call = self.call();
        check_packages(&packages)?;
        self.refuse_if_running()?;
        authorize(conn, &header, "org.andromeda.update.preview").await?;
        let emitter = only_to_caller(emitter, &header);
        let user = Some(andromeda_rt::bus::caller(conn, &header).await?.uid);
        let request = Request { scope: Scope::All, add: packages, dry_run: true, accepted: Vec::new(), user };
        Ok(self.start(request, conn, emitter).await?)
    }

    /// Starts an update of the Andromeda repository packages only. Not gated by the Arch news. Fails with a message
    /// that starts "needs a system update first" when they need newer system packages (a partial upgrade).
    async fn upgrade_andromeda(
        &self,
        #[zbus(header)] header: Header<'_>,
        #[zbus(connection)] conn: &Connection,
        #[zbus(signal_emitter)] emitter: SignalEmitter<'_>,
    ) -> Result<(), CallError> {
        let _call = self.call();
        self.refuse_if_running()?;
        authorize(conn, &header, "org.andromeda.update.upgrade").await?;
        let user = Some(andromeda_rt::bus::caller(conn, &header).await?.uid);
        let request = Request { scope: Scope::Andromeda, add: Vec::new(), dry_run: false, accepted: Vec::new(), user };
        Ok(self.start(request, conn, emitter).await?)
    }

    /// The user's "yes" to the `questions` a `Finished` listed: runs that update again (`andromeda`: the
    /// Andromeda-only one) and answers them yes. Commits only when every question the run asks is one of these;
    /// any other gets the safe answer and `Finished` lists the run's questions with the message "the plan changed:
    /// nothing was changed".
    async fn upgrade_accepting(
        &self,
        andromeda: bool,
        questions: Vec<String>,
        #[zbus(header)] header: Header<'_>,
        #[zbus(connection)] conn: &Connection,
        #[zbus(signal_emitter)] emitter: SignalEmitter<'_>,
    ) -> Result<(), CallError> {
        let _call = self.call();
        if questions.is_empty() || !questions_bounded(&questions) {
            return Err(zbus::fdo::Error::InvalidArgs("questions: 1 to 256, each at most 4096 bytes".into()).into());
        }
        self.refuse_if_running()?;
        authorize(conn, &header, "org.andromeda.update.upgrade").await?;
        let scope = if andromeda { Scope::Andromeda } else { Scope::All };
        let user = Some(andromeda_rt::bus::caller(conn, &header).await?.uid);
        let request = Request { scope, add: Vec::new(), dry_run: false, accepted: questions, user };
        Ok(self.start(request, conn, emitter).await?)
    }

    /// The user authenticates now for tonight's 02:00 run (`andromeda-update-tonight.timer`); `false` cancels.
    async fn schedule_tonight(
        &self,
        enable: bool,
        #[zbus(header)] header: Header<'_>,
        #[zbus(connection)] conn: &Connection,
        #[zbus(signal_emitter)] emitter: SignalEmitter<'_>,
    ) -> Result<(), CallError> {
        let _call = self.call();
        // Cancelling someone's scheduled update needs the same right as scheduling it.
        authorize(conn, &header, "org.andromeda.update.upgrade").await?;
        if enable {
            let user = andromeda_rt::bus::caller(conn, &header).await?.uid;
            self.keep_tonight(now_secs(), user).await.map_err(|e| zbus::fdo::Error::IOError(e.to_string()))?;
        } else {
            self.remove_tonight().await;
        }
        set_tonight_timer(conn, enable).await;
        self.tonight_changed(&emitter).await.logged("emit tonight_changed");
        Ok(())
    }

    /// What snapshots the system before an update: "snap-pac", "snapper" or "" (none).
    #[zbus(property)]
    async fn snapshots(&self, #[zbus(connection)] conn: &Connection) -> String {
        snapshot::mode(conn).await.to_owned()
    }

    #[zbus(property)]
    async fn tonight(&self) -> bool {
        self.tonight_token().await.is_some_and(|(scheduled, _)| now_secs() - scheduled <= TONIGHT_MAX_AGE)
    }

    /// Called by andromeda-update-tonight.service (root). Consumes the token, on battery too: while it is there, the
    /// timer wakes the machine every night. Runs only on AC and while every graphical session is locked, so nobody's
    /// open work is interrupted.
    async fn run_tonight(
        &self,
        #[zbus(header)] header: Header<'_>,
        #[zbus(connection)] conn: &Connection,
        #[zbus(signal_emitter)] emitter: SignalEmitter<'_>,
    ) -> zbus::fdo::Result<()> {
        let _call = self.call();
        if andromeda_rt::bus::caller(conn, &header).await?.uid != 0 {
            return Err(zbus::fdo::Error::AccessDenied("RunTonight is for the timer".into()));
        }
        let Some((scheduled, user)) = self.tonight_token().await else { return Ok(()) };
        self.remove_tonight().await;
        set_tonight_timer(conn, false).await;
        self.tonight_changed(&emitter).await.logged("emit tonight_changed");
        // A token older than a day was for a night that passed (machine off then).
        if now_secs() - scheduled > TONIGHT_MAX_AGE {
            return Ok(());
        }
        // The token is gone now: every refusal is reported, or the page would only see "Tonight" switch off.
        let refused = if on_battery(Path::new("/sys/class/power_supply")) {
            Some("the computer ran on battery at 02:00".to_owned())
        } else if all_sessions_locked(conn).await {
            let request = Request { scope: Scope::All, add: Vec::new(), dry_run: false, accepted: Vec::new(), user };
            let started = self.start(request, conn, emitter.clone()).await;
            started.err().map(|e| e.to_string())
        } else {
            Some("a session was unlocked at 02:00".to_owned())
        };
        if let Some(reason) = refused {
            log::info!("tonight: not updating: {reason}");
            let message = format!("tonight's update did not run: {reason}");
            Self::finished(&emitter, false, &message, vec![], vec![], false).await.logged("emit Finished");
        }
        Ok(())
    }

    /// "I have read this": Arch news up to `until` no longer blocks `Upgrade`; capped at the newest item in the feed.
    async fn mark_news_read(
        &self,
        until: i64,
        #[zbus(header)] header: Header<'_>,
        #[zbus(connection)] conn: &Connection,
    ) -> Result<(), CallError> {
        let _call = self.call();
        authorize(conn, &header, "org.andromeda.update.news").await?;
        let relay = Relay::of(andromeda_rt::bus::caller(conn, &header).await?.uid);
        let items = tokio::task::spawn_blocking(move || news::fetch(relay.as_ref()))
            .await
            .map_err(|e| zbus::fdo::Error::Failed(e.to_string()))?
            .map_err(|e| zbus::fdo::Error::Failed(format!("{e:#}")))?;
        let newest = items.iter().map(|i| i.published).max().unwrap_or(0);
        let token = until.min(newest).max(self.read_token().await);
        Ok(self.write_token(token).await.map_err(|e| zbus::fdo::Error::IOError(e.to_string()))?)
    }

    #[zbus(signal)]
    async fn progress(emitter: &SignalEmitter<'_>, stage: &str, percent: i32, package: &str) -> zbus::Result<()>;

    /// Names given to `Install` or `PreviewInstall` that no sync database holds; before that run's `Finished`.
    #[zbus(signal)]
    async fn not_found(emitter: &SignalEmitter<'_>, names: Vec<String>) -> zbus::Result<()>;

    /// `targets`: "name version" to install, "-name" to remove. `questions`: non-empty when the run asked something
    /// the user has not accepted (nothing was committed). `andromeda`: the run was the Andromeda-only update, the
    /// scope an `UpgradeAccepting` for these questions takes. The questions of an `Install` run go back to `Install`.
    #[zbus(signal)]
    async fn finished(
        emitter: &SignalEmitter<'_>,
        ok: bool,
        message: &str,
        targets: Vec<String>,
        questions: Vec<String>,
        andromeda: bool,
    ) -> zbus::Result<()>;
}

/// The number in a state file; `None` when it is missing or not a number.
async fn read_number(file: &Path) -> Option<i64> {
    match tokio::fs::read_to_string(file).await {
        Ok(text) => text.trim().parse().ok(),
        Err(_) => None,
    }
}

#[cfg(test)]
mod tests {
    use std::collections::HashMap;

    use zbus::{DBusError, Message};

    use super::{
        Duration, Helper, Ordering, accepts, consented, install_message, on_battery, package_name, taken_over, told,
        verdict,
    };
    use crate::apps::Stop;
    use crate::guard;
    use crate::transaction::{NEEDS_SYSTEM, Outcome, Scope};

    #[test]
    fn on_battery_only_while_a_battery_of_the_machine_discharges() {
        let root = tempfile::tempdir().unwrap();
        let supply = |name: &str, files: &[(&str, &str)]| {
            let dir = root.path().join(name);
            std::fs::create_dir_all(&dir).unwrap();
            for (file, text) in files {
                std::fs::write(dir.join(file), format!("{text}\n")).unwrap();
            }
        };
        assert!(!on_battery(&root.path().join("missing")));
        supply("hidpp_battery_0", &[("type", "Battery"), ("scope", "Device"), ("status", "Discharging")]);
        assert!(!on_battery(root.path()), "a desktop with a wireless mouse");
        supply("BAT0", &[("type", "Battery"), ("status", "Discharging")]);
        supply("AC", &[("type", "Mains"), ("online", "0")]);
        assert!(on_battery(root.path()));
        supply("ucsi-source-psy-1", &[("type", "USB"), ("online", "1")]);
        assert!(!on_battery(root.path()), "a charger too weak for the load still counts as AC");
    }

    #[test]
    fn only_plain_package_names_are_taken() {
        for name in ["firefox", "gtk4", "libc++", "python-zbus.git", "a@1", &"a".repeat(128)] {
            assert!(package_name(name), "{name}");
        }
        let long = "a".repeat(129);
        for name in [
            "",
            "-S",
            "--root=/",
            ".hidden",
            "core/bash",
            "/tmp/x.pkg.tar",
            "https://x",
            "a b",
            "a\n",
            "a>=1",
            "Firefox",
            &long,
        ] {
            assert!(!package_name(name), "{name}");
        }
    }

    #[test]
    fn the_question_names_what_is_installed() {
        let names = |n: usize| -> Vec<String> { (1..=n).map(|i| format!("p{i}")).collect() };
        let message = |n| install_message(&names(n));
        assert_eq!(message(1), "Authentication is required to install p1, and update the system");
        let end = "p1, p2, p3, p4, p5 and 2 more, and update the system";
        assert_eq!(message(7), format!("Authentication is required to install {end}"));
    }

    #[test]
    fn an_open_call_keeps_the_helper_until_it_is_answered() {
        let helper = Helper::new("/nowhere".into());
        assert!(helper.may_exit(false, Duration::ZERO) && !helper.may_exit(false, Duration::from_secs(60)));
        let prompt = helper.call();
        let other = helper.call();
        drop(other);
        assert!(!helper.may_exit(false, Duration::ZERO), "the password is being typed");
        assert!(helper.may_exit(true, Duration::ZERO), "a stop does not wait for it");
        drop(prompt);
        assert!(helper.may_exit(false, Duration::ZERO));
        helper.running.store(true, Ordering::SeqCst);
        assert!(!helper.may_exit(false, Duration::ZERO) && !helper.may_exit(true, Duration::ZERO));
    }

    #[test]
    fn tonights_token_names_who_asked_and_an_older_one_names_nobody() {
        let dir = tempfile::tempdir().unwrap();
        let helper = Helper::new(dir.path().join("state"));
        andromeda_rt::runtime(1).unwrap().block_on(async {
            assert_eq!(helper.tonight_token().await, None);
            helper.keep_tonight(super::now_secs(), 1000).await.unwrap();
            assert_eq!(helper.tonight_token().await.and_then(|(_, user)| user), Some(1000));
            assert!(helper.tonight().await);
            let earlier = super::now_secs();
            tokio::fs::write(helper.tonight_file(), earlier.to_string()).await.unwrap();
            assert_eq!(helper.tonight_token().await, Some((earlier, None)));
            assert!(helper.tonight().await);
        });
    }

    #[test]
    fn a_dismissed_prompt_is_a_cancellation_and_a_refusal_is_not() {
        let action = "org.andromeda.update.upgrade";
        let mut details = HashMap::new();
        assert!(verdict(true, &details, action).is_ok());
        let call = Message::method_call("/org/andromeda/UpdateHelper1", "Upgrade").sender(":1.1").build(&()).unwrap();
        let name = |details: &HashMap<String, String>| {
            let reply = verdict(false, details, action).unwrap_err().create_reply(&call.header()).unwrap();
            reply.header().error_name().unwrap().as_str().to_owned()
        };
        assert_eq!(name(&details), "org.freedesktop.DBus.Error.AccessDenied");
        details.insert("polkit.dismissed".into(), String::new());
        assert_eq!(name(&details), "org.freedesktop.DBus.Error.AccessDenied");
        details.insert("polkit.dismissed".into(), "true".into());
        assert_eq!(name(&details), "org.freedesktop.PolicyKit1.Error.Cancelled");
    }

    fn strings(items: &[&str]) -> Vec<String> {
        items.iter().map(|s| (*s).to_owned()).collect()
    }

    #[test]
    fn consent_with_a_changed_plan_is_refused() {
        let seen = strings(&["remove a", "remove b"]);
        assert!(consented(&strings(&["remove b", "remove a"]), &seen));
        assert!(!consented(&strings(&["remove a", "remove b", "remove c"]), &seen));
        assert!(consented(&strings(&["remove a"]), &seen));
        assert!(consented(&[], &seen));
        assert!(!consented(&seen, &[]));
    }

    #[test]
    fn a_failed_migration_does_not_hide_the_questions() {
        let run = |targets: &[&str], questions: &[&str], committed| Outcome {
            targets: strings(targets),
            questions: strings(questions),
            committed,
        };
        let failed = || Err(anyhow::anyhow!("migration 001 failed"));
        let (ok, message, targets, questions) = told(run(&["a 2"], &["remove b"], false), failed(), false, false);
        assert_eq!((ok, message.as_str()), (false, "needs a choice"));
        assert_eq!((targets, questions), (strings(&["a 2"]), strings(&["remove b"])));
        let (ok, message, _, questions) = told(run(&["a 2"], &["remove b"], true), failed(), false, true);
        assert_eq!((ok, message.as_str()), (false, "updated, but migration 001 failed"));
        assert!(questions.is_empty(), "they were accepted");
        assert!(told(run(&["a 2"], &[], true), Ok(()), false, false).0);
        assert!(told(run(&[], &[], false), Ok(()), false, false).0, "nothing to update");
        assert!(!told(run(&["a 2"], &[], false), Ok(()), false, false).0);
    }

    #[test]
    fn only_a_full_update_takes_over_what_cannot_be_repaired() {
        let dir = tempfile::tempdir().unwrap();
        let lines = strings(&["linux 2-1", "-old", "lib 1-1 dependency"]);
        guard::begin(dir.path(), &lines).unwrap().start().unwrap();
        let gone = || Err(Stop::error("update-first", "commit: failed to retrieve some files").context("repair"));
        assert_eq!(taken_over(gone(), Scope::All, dir.path()).unwrap(), ["linux 2-1", "lib 1-1 dependency"]);
        let other = taken_over(gone(), Scope::Andromeda, dir.path()).unwrap_err();
        assert!(format!("{other:#}").starts_with(NEEDS_SYSTEM));
        assert!(taken_over(Err(anyhow::anyhow!("dpkg --configure -a")), Scope::All, dir.path()).is_err());
        assert!(taken_over(Ok(()), Scope::All, dir.path()).unwrap().is_empty());
        assert!(dir.path().join(guard::JOURNAL).exists());
    }

    #[test]
    fn a_commit_time_question_in_accepted_is_answered_yes() {
        // The first run's commit asked for the key; the consent run's prepare asks nothing.
        let accepted = strings(&["import PGP key ABCD (Packager <p@example.org>)"]);
        assert!(consented(&[], &accepted));
        assert!(accepts(&accepted, "import PGP key ABCD (Packager <p@example.org>)"));
        assert!(!accepts(&accepted, "import PGP key EF01 (Other <o@example.org>)"));
        let asked = strings(&["import PGP key ABCD (Packager <p@example.org>)", "remove c"]);
        assert!(!consented(&asked, &accepted));
    }
}
