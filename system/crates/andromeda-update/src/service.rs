//! `org.andromeda.Update1` on the session bus at `/org/andromeda/Update1`: one check of every source, its result as
//! properties, and the Arch news read token. Scheduling (daily, on AC, unmetered) belongs to the shell's client.

use std::collections::HashMap;
use std::path::{Path, PathBuf};
use std::sync::{Arc, Mutex, MutexGuard, PoisonError};
use std::time::{Duration, Instant, SystemTime, UNIX_EPOCH};

use serde::{Deserialize, Serialize};
use tokio::sync::Notify;
use zbus::message::Header;
use zbus::object_server::{InterfaceRef, SignalEmitter};
use zbus::{Connection, interface};

use andromeda_update::{
    history, news,
    repo::{self, Channel},
};

use crate::db_watch::Watch;
use crate::{flatpak, fwupd, packages, snap};
use andromeda_rt::logged::Logged;
use andromeda_rt::network::metered;
use andromeda_rt::notify;
use andromeda_rt::proxy::Relay;

pub const PATH: &str = "/org/andromeda/Update1";
/// checkupdates downloads every sync database; firmware and Flatpak answer faster.
const SOURCE_TIMEOUT: Duration = Duration::from_secs(180);
/// A result younger than this needs no new check when Settings opens the page.
const FRESH: i64 = 3600;

/// (group: andromeda | system | apps | snaps | firmware | held, name, current version, new version, download bytes)
pub type Row = (String, String, String, String, u64);

/// (source: system | apps | snaps | firmware | news, state: checking | ok | absent | failed, when it finished in
/// unix seconds, reason of a failure: network | timeout | tool | busy | other, the tool's own message)
pub type Source = (String, String, i64, String, String);

/// The groups of the "system" source.
const PACKAGES: [&str; 3] = ["andromeda", "system", "held"];

fn package_rows((list, held): (Vec<packages::Update>, Vec<packages::Update>)) -> Vec<Row> {
    let rows = list.into_iter().map(|u| {
        let group = if u.ours { "andromeda" } else { "system" };
        (group.into(), u.name, u.old, u.new, u.size)
    });
    rows.chain(held.into_iter().map(|u| ("held".into(), u.name, u.old, u.new, 0))).collect()
}

/// What one source answered: its rows, or `None` when it does not exist on this system.
type Answer<T> = anyhow::Result<Option<T>>;

/// Why a source failed, as a word the page turns into a sentence.
fn reason(message: &str) -> &'static str {
    let has = |words: &[&str]| words.iter().any(|word| message.contains(word));
    if has(&["timed out", "Timeout was reached"]) {
        "timeout"
    } else if has(&["No such file or directory (os error 2)"]) {
        "tool"
    } else if has(&["unable to lock database"]) {
        "busy"
    } else if has(&[
        "resolve",
        "Cannot fetch updates",
        "failed to retrieve",
        "onnection",
        "etwork is unreachable",
        "dns",
    ]) {
        "network"
    } else {
        "other"
    }
}

/// The last check's result on disk, so a new login shows it instead of an empty list.
#[derive(Serialize, Deserialize)]
struct Saved {
    last_check: i64,
    updates: Vec<Row>,
    unread: Vec<news::Item>,
    news_known: bool,
    errors: Vec<String>,
    sources: Vec<Source>,
    #[serde(default)]
    channel: Option<Channel>,
    #[serde(default)]
    waiting_for_stable: bool,
}

#[derive(Default)]
struct State {
    updates: Vec<Row>,
    unread: Vec<news::Item>,
    /// A news fetch succeeded, in this run or in the saved result; until then the System group stays blocked.
    news_known: bool,
    last_check: i64,
    /// When the running or the last check began: a package database change before it is in its result.
    started: Option<Instant>,
    run: Run,
    errors: Vec<String>,
    sources: Vec<Source>,
    channel: Option<Channel>,
    waiting_for_stable: bool,
    channel_revision: u64,
    check_ended: Arc<Notify>,
}

impl State {
    fn select_channel(&mut self, channel: Option<Channel>) -> bool {
        if channel == self.channel {
            return false;
        }
        self.channel = channel;
        self.channel_revision += 1;
        self.waiting_for_stable = false;
        self.last_check = 0;
        self.updates.retain(|row| row.0 != "andromeda");
        true
    }

    fn source_done<T>(&mut self, name: &str, groups: &[&str], answer: Answer<T>, rows: impl FnOnce(T) -> Vec<Row>) {
        let (word, why, message) = match answer {
            Ok(found) => {
                let word = if found.is_some() { "ok" } else { "absent" };
                self.updates.retain(|row| !groups.contains(&row.0.as_str()));
                self.updates.extend(found.map(rows).unwrap_or_default());
                (word, "", String::new())
            }
            Err(e) => {
                let message = format!("{e:#}");
                log::warn!("{name}: {message}");
                self.errors.push(format!("{name}: {message}"));
                ("failed", reason(&message), message)
            }
        };
        if let Some(source) = self.sources.iter_mut().find(|source| source.0 == name) {
            *source = (name.into(), word.into(), now(), why.into(), message);
        }
    }
}

#[derive(Default, Clone, Copy, PartialEq, Eq, Debug)]
enum Run {
    #[default]
    Idle,
    /// `scheduled`: the check came from the daily timer and may notify.
    Checking { scheduled: bool },
}

/// Owns the `Checking` state of one check; dropping it, also on panic, returns the state to `Idle`.
struct CheckGuard(Option<Arc<Mutex<State>>>);

impl CheckGuard {
    fn begin(state: &Arc<Mutex<State>>, scheduled: bool) -> Option<Self> {
        let mut s = state.lock().unwrap_or_else(PoisonError::into_inner);
        if s.run != Run::Idle {
            return None;
        }
        s.run = Run::Checking { scheduled };
        s.started = Some(Instant::now());
        Some(Self(Some(state.clone())))
    }

    /// Returns to `Idle` under the caller's lock and tells whether the check was scheduled.
    fn finish(mut self, state: &mut State) -> bool {
        self.0 = None;
        state.check_ended.notify_waiters();
        matches!(std::mem::take(&mut state.run), Run::Checking { scheduled: true })
    }
}

impl Drop for CheckGuard {
    fn drop(&mut self) {
        if let Some(state) = self.0.take() {
            let mut state = state.lock().unwrap_or_else(PoisonError::into_inner);
            state.run = Run::Idle;
            state.check_ended.notify_waiters();
        }
    }
}

#[derive(Clone)]
pub struct Update {
    cache: PathBuf,
    state_dir: PathBuf,
    state: Arc<Mutex<State>>,
}

fn now() -> i64 {
    SystemTime::now().duration_since(UNIX_EPOCH).map_or(0, |d| i64::try_from(d.as_secs()).unwrap_or(i64::MAX))
}

/// A time that is still to come was written while the clock was ahead: it counts for nothing.
fn notified_lately(last: i64, now: i64) -> bool {
    (0..20 * 3600).contains(&(now - last))
}

async fn bounded<T>(what: &str, work: impl Future<Output = anyhow::Result<T>>) -> anyhow::Result<T> {
    tokio::time::timeout(SOURCE_TIMEOUT, work).await.unwrap_or_else(|_| Err(anyhow::anyhow!("{what}: timed out")))
}

impl Update {
    pub fn new(cache: PathBuf, state_dir: PathBuf) -> Self {
        let channel = repo::channel();
        let mut state =
            load(&state_dir.join(SAVED), packages::WATCH).filter(|state| state.channel == channel).unwrap_or_default();
        state.channel = channel;
        Self { cache, state_dir, state: Arc::new(Mutex::new(state)) }
    }

    pub fn checked(&self) -> bool {
        self.lock().last_check > 0
    }

    async fn save(&self) {
        let saved = {
            let state = self.lock();
            Saved {
                last_check: state.last_check,
                updates: state.updates.clone(),
                unread: state.unread.clone(),
                news_known: state.news_known,
                errors: state.errors.clone(),
                sources: state.sources.clone(),
                channel: state.channel,
                waiting_for_stable: state.waiting_for_stable,
            }
        };
        let file = self.state_dir.join(SAVED);
        let write = async {
            let part = file.with_extension("part");
            tokio::fs::create_dir_all(&self.state_dir).await?;
            tokio::fs::write(&part, serde_json::to_vec(&saved)?).await?;
            tokio::fs::rename(&part, &file).await
        };
        if let Err(e) = write.await {
            log::warn!("cannot save the result: {e}");
        }
    }

    fn lock(&self) -> MutexGuard<'_, State> {
        self.state.lock().unwrap_or_else(PoisonError::into_inner)
    }

    fn token_file(&self) -> PathBuf {
        self.state_dir.join("news-read")
    }

    async fn read_token(&self) -> i64 {
        read_number(&self.token_file()).await
    }

    async fn emit_all(iface: &InterfaceRef<Self>) {
        let this = iface.get().await;
        let emitter = iface.signal_emitter();
        this.updates_changed(emitter).await.logged("emit updates_changed");
        this.news_changed(emitter).await.logged("emit news_changed");
        this.news_blocks_system_changed(emitter).await.logged("emit news_blocks_system_changed");
        this.sources_changed(emitter).await.logged("emit sources_changed");
        this.errors_changed(emitter).await.logged("emit errors_changed");
        this.last_check_changed(emitter).await.logged("emit last_check_changed");
        this.checking_changed(emitter).await.logged("emit checking_changed");
        this.channel_changed(emitter).await.logged("emit channel_changed");
        this.waiting_for_stable_changed(emitter).await.logged("emit waiting_for_stable_changed");
    }

    fn package_db(&self, channel: Option<Channel>) -> PathBuf {
        self.cache.join(if channel == Some(Channel::Stable) { "checkup-db-stable" } else { DB })
    }

    pub async fn refresh_channel(&self, conn: &Connection, emitter: &SignalEmitter<'_>) {
        let changed = Instant::now();
        let ended = {
            let mut state = self.lock();
            if !state.select_channel(repo::channel()) {
                return;
            }
            state.check_ended.clone()
        };
        let (this, conn, signal) = (self.clone(), conn.clone(), emitter.to_owned());
        tokio::spawn(async move {
            let guard = loop {
                let done = ended.notified();
                if this.lock().started.is_some_and(|started| started >= changed) {
                    return;
                }
                if let Some(guard) = CheckGuard::begin(&this.state, false) {
                    break guard;
                }
                done.await;
            };
            this.checking_changed(&signal).await.logged("emit checking_changed");
            this.spawn_check(conn, guard);
        });
        self.channel_changed(emitter).await.logged("emit channel_changed");
        self.waiting_for_stable_changed(emitter).await.logged("emit waiting_for_stable_changed");
    }

    /// A package database change at `changed` (`db_watch`): starts a check unless one began after it. False while a
    /// check that began before it still runs; the caller asks again later. On a metered network, where the scheduled
    /// check is skipped too, only what was installed leaves the list.
    pub async fn check_after_change(&self, conn: &Connection, changed: Instant) -> bool {
        {
            let state = self.lock();
            if state.started.is_some_and(|started| started >= changed) {
                return true;
            }
            if state.run != Run::Idle {
                return false;
            }
        }
        if metered().await {
            log::info!("package database changed; check skipped: metered network");
            if self.relist(packages::relist(&self.package_db(repo::channel()))).await
                && let Ok(iface) = conn.object_server().interface::<_, Self>(PATH).await
            {
                self.updates_changed(iface.signal_emitter()).await.logged("emit updates_changed");
            }
            return true;
        }
        let Some(guard) = CheckGuard::begin(&self.state, false) else { return false };
        log::info!("package database changed: checking again");
        if let Ok(iface) = conn.object_server().interface::<_, Self>(PATH).await {
            self.checking_changed(iface.signal_emitter()).await.logged("emit checking_changed");
        }
        self.spawn_check(conn.clone(), guard);
        true
    }

    /// Puts `left` in the place of the last check's package rows; false when there was none, or another check began.
    async fn relist(
        &self,
        left: impl Future<Output = anyhow::Result<(Vec<packages::Update>, Vec<packages::Update>)>>,
    ) -> bool {
        let started = {
            let state = self.lock();
            if state.last_check == 0 {
                return false;
            }
            state.started
        };
        let rows = match bounded("system", left).await {
            Ok(left) => package_rows(left),
            Err(e) => {
                log::warn!("the last list again: {e:#}");
                return false;
            }
        };
        let mut state = self.lock();
        if state.run != Run::Idle || state.started != started {
            return false;
        }
        state.updates.retain(|row| !PACKAGES.contains(&row.0.as_str()));
        state.updates.extend(rows);
        true
    }

    /// A panicking check has already reset `run` through its guard; this tells clients so.
    fn spawn_check(&self, conn: Connection, guard: CheckGuard) {
        let this = self.clone();
        let task = tokio::spawn({
            let conn = conn.clone();
            async move { this.run_check(conn, guard).await }
        });
        tokio::spawn(async move {
            if task.await.is_err()
                && let Ok(iface) = conn.object_server().interface::<_, Self>(PATH).await
            {
                Self::emit_all(&iface).await;
            }
        });
    }

    /// The packages part of a check; its answer is dropped when the channel changed meanwhile.
    async fn check_system(&self, conn: &Connection, db: &Path, channel: Option<Channel>, revision: u64) {
        let answer = bounded("system", async { packages::check(db).await.map(Some) }).await;
        let waiting = if channel == Some(Channel::Stable) && answer.is_ok() {
            match bounded("stable version comparison", packages::waiting_for_stable(db)).await {
                Ok(waiting) => Some(waiting),
                Err(e) => {
                    log::warn!("stable version comparison: {e:#}");
                    None
                }
            }
        } else {
            None
        };
        // One apt source of many failed, perhaps: what the others have is still worth a row.
        let relisted = if cfg!(feature = "apt") && answer.is_err() {
            match bounded("system", packages::relist(db)).await {
                Ok(list) => Some(list),
                Err(e) => {
                    log::warn!("the packages other sources offer: {e:#}");
                    None
                }
            }
        } else {
            None
        };
        {
            let mut state = self.lock();
            if state.channel_revision != revision {
                return;
            }
            if let Some(waiting) = waiting {
                state.waiting_for_stable = waiting;
            }
            if let Some(list) = relisted {
                state.updates.retain(|row| !PACKAGES.contains(&row.0.as_str()));
                state.updates.extend(package_rows(list));
            }
            state.source_done("system", &PACKAGES, answer, package_rows);
        }
        self.emit_sources(conn).await;
    }

    async fn run_check(&self, conn: Connection, guard: CheckGuard) {
        let (channel, revision) = {
            let mut state = self.lock();
            state.select_channel(repo::channel());
            state.errors.clear();
            state.sources.clear();
            let snaps = cfg!(feature = "apt").then_some("snaps");
            for name in ["system", "apps"].into_iter().chain(snaps).chain(["firmware", "news"]) {
                state.sources.push((name.into(), "checking".into(), 0, String::new(), String::new()));
            }
            (state.channel, state.channel_revision)
        };
        let db = self.package_db(channel);
        self.emit_sources(&conn).await;
        tokio::join!(
            self.check_system(&conn, &db, channel, revision),
            async {
                let answer = bounded("apps", flatpak::check()).await;
                self.source_done(&conn, "apps", &["apps"], answer, |list| {
                    list.into_iter().map(|u| ("apps".into(), u.id, String::new(), u.version, u.size)).collect()
                })
                .await;
            },
            async {
                // The apt helper refreshes snaps with the system upgrade; the Arch helper does not.
                if cfg!(feature = "apt") {
                    let answer = bounded("snaps", async { snap::check().await.map(Some) }).await;
                    self.source_done(&conn, "snaps", &["snaps"], answer, |list| {
                        list.into_iter().map(|u| ("snaps".into(), u.name, String::new(), u.version, u.size)).collect()
                    })
                    .await;
                }
            },
            async {
                let answer = bounded("firmware", async {
                    let system = Connection::system().await?;
                    fwupd::check(&system).await
                })
                .await;
                self.source_done(&conn, "firmware", &["firmware"], answer, |list| {
                    list.into_iter().map(|u| ("firmware".into(), u.device, u.current, u.version, u.size)).collect()
                })
                .await;
            },
            async {
                let fetch = || news::fetch(Relay::own().as_ref());
                let feed = bounded("news", async { tokio::task::spawn_blocking(fetch).await?.map(Some) }).await;
                let token = self.read_token().await;
                if let Ok(Some(items)) = &feed {
                    let mut state = self.lock();
                    state.unread = news::unread(items, token);
                    state.news_known = true;
                }
                self.source_done(&conn, "news", &[], feed, |_| Vec::new()).await;
            },
        );
        let current = {
            let mut state = self.lock();
            let current = state.channel_revision == revision;
            if current {
                state.last_check = now();
            }
            current
        };
        if current {
            self.save().await;
        }
        let (scheduled, count) = {
            let mut state = self.lock();
            (guard.finish(&mut state), state.updates.iter().filter(|row| row.0 != "held").count())
        };
        if let Ok(iface) = conn.object_server().interface::<_, Self>(PATH).await {
            Self::emit_all(&iface).await;
        }
        if current && scheduled && count > 0 {
            self.notify(&conn, count).await;
        }
    }

    async fn emit_sources(&self, conn: &Connection) {
        if let Ok(iface) = conn.object_server().interface::<_, Self>(PATH).await {
            self.sources_changed(iface.signal_emitter()).await.logged("emit sources_changed");
        }
    }

    /// Records one source's answer as soon as it is in. A failed source keeps the rows of its last good answer.
    async fn source_done<T>(
        &self,
        conn: &Connection,
        name: &str,
        groups: &[&str],
        answer: Answer<T>,
        rows: impl FnOnce(T) -> Vec<Row>,
    ) {
        self.lock().source_done(name, groups, answer, rows);
        self.emit_sources(conn).await;
    }

    /// One notification a day at most; a click opens Settings › Software Update (x-andromeda-settings-page).
    async fn notify(&self, conn: &Connection, count: usize) {
        // At most one a day: 20 h apart, so the daily timer's random delay never skips a day.
        let file = self.state_dir.join("notified-at");
        let last = read_number(&file).await;
        if notified_lately(last, now()) {
            return;
        }
        let body =
            if count == 1 { "1 update is available".to_owned() } else { format!("{count} updates are available") };
        let notice = notify::Notice {
            app: "Software Update",
            replaces: 0,
            icon: "system-software-update",
            summary: "Software Update",
            body: &body,
            actions: &["default", "Open"],
            hints: HashMap::from([
                ("x-andromeda-settings-page", "software-update".into()),
                ("category", "system".into()),
            ]),
        };
        let reply = notify::notify(conn, &notice).await;
        match reply {
            Ok(_) => {
                if let Err(e) = write_number(&self.state_dir, &file, now()).await {
                    log::warn!("notify: cannot record the time: {e}");
                }
            }
            Err(e) => log::warn!("notify: {e}"),
        }
    }
}

#[interface(name = "org.andromeda.Update1")]
impl Update {
    /// `early`, `stable`, or `other` for a source outside the two Andromeda channels.
    #[zbus(property)]
    #[allow(clippy::unused_self)] // read from the source file each time: it can be edited by hand
    fn channel(&self) -> &str {
        repo::channel().map_or("other", Channel::name)
    }

    #[zbus(property)]
    fn waiting_for_stable(&self) -> bool {
        self.lock().waiting_for_stable
    }

    /// Switches between `early` and `stable` and starts a fresh check. Installed packages stay at their current
    /// versions when switching to Stable and receive upgrades once Stable catches up.
    async fn set_channel(
        &self,
        channel: &str,
        #[zbus(header)] header: Header<'_>,
        #[zbus(connection)] conn: &Connection,
        #[zbus(signal_emitter)] emitter: SignalEmitter<'_>,
    ) -> zbus::fdo::Result<()> {
        if andromeda_rt::bus::caller(conn, &header).await?.uid != rustix::process::geteuid().as_raw() {
            return Err(zbus::fdo::Error::AccessDenied(
                "only this session's user may change the update channel".into(),
            ));
        }
        Channel::parse(channel)
            .ok_or_else(|| zbus::fdo::Error::InvalidArgs("channel must be early or stable".into()))?;
        let system = Connection::system().await?;
        helper_proxy(&system).await?.call::<_, _, ()>("SetChannel", &(channel,)).await?;
        self.refresh_channel(conn, &emitter).await;
        Ok(())
    }

    #[zbus(property)]
    fn updates(&self) -> Vec<Row> {
        self.lock().updates.clone()
    }

    /// Unread Arch news, newest first: (title, link, published unix seconds).
    #[zbus(property)]
    fn news(&self) -> Vec<(String, String, i64)> {
        self.lock().unread.iter().map(|i| (i.title.clone(), i.link.clone(), i.published)).collect()
    }

    /// True while unread news, or no successful news fetch yet, blocks the System group (the helper checks the
    /// same token before `Upgrade`).
    #[zbus(property)]
    fn news_blocks_system(&self) -> bool {
        let state = self.lock();
        news::GATES && (!state.news_known || !state.unread.is_empty())
    }

    #[zbus(property)]
    fn last_check(&self) -> i64 {
        self.lock().last_check
    }

    #[zbus(property)]
    fn checking(&self) -> bool {
        self.lock().run != Run::Idle
    }

    /// Each source's own state, updated as it answers during a check; empty before the first check.
    #[zbus(property)]
    fn sources(&self) -> Vec<Source> {
        self.lock().sources.clone()
    }

    /// One line per source that failed; the other sources still report.
    #[zbus(property)]
    fn errors(&self) -> Vec<String> {
        self.lock().errors.clone()
    }

    /// Starts a check of every source and returns at once; `Checking` turns false when the results are in. A call
    /// while a check runs does nothing.
    async fn check(
        &self,
        #[zbus(signal_emitter)] emitter: SignalEmitter<'_>,
        #[zbus(connection)] conn: &Connection,
    ) -> zbus::fdo::Result<()> {
        let Some(guard) = CheckGuard::begin(&self.state, false) else { return Ok(()) };
        self.checking_changed(&emitter).await.logged("emit checking_changed");
        self.spawn_check(conn.clone(), guard);
        Ok(())
    }

    /// Settings opened the page: a check unless the last one is recent or the network is metered.
    async fn check_if_old(
        &self,
        #[zbus(signal_emitter)] emitter: SignalEmitter<'_>,
        #[zbus(connection)] conn: &Connection,
    ) -> zbus::fdo::Result<()> {
        if (0..FRESH).contains(&(now() - self.lock().last_check)) || metered().await {
            return Ok(());
        }
        self.check(emitter, conn).await
    }

    /// The newest package updates of the system log, newest first: (unix seconds, [(name, old version, new version)]).
    async fn history(&self) -> zbus::fdo::Result<Vec<history::Entry>> {
        tokio::task::spawn_blocking(packages::history)
            .await
            .map_err(|e| zbus::fdo::Error::Failed(e.to_string()))?
            .map_err(|e| zbus::fdo::Error::IOError(e.to_string()))
    }

    /// The daily timer's check (andromeda-update-check.timer): skipped on a metered network, where a
    /// sync of the package databases and the Flatpak and firmware metadata costs the user data.
    async fn check_scheduled(
        &self,
        #[zbus(signal_emitter)] emitter: SignalEmitter<'_>,
        #[zbus(connection)] conn: &Connection,
    ) -> zbus::fdo::Result<()> {
        if metered().await {
            log::info!("scheduled check skipped: metered network");
            return Ok(());
        }
        let Some(guard) = CheckGuard::begin(&self.state, true) else { return Ok(()) };
        self.checking_changed(&emitter).await.logged("emit checking_changed");
        self.spawn_check(conn.clone(), guard);
        Ok(())
    }

    /// "I have read this": news published up to `until` (unix seconds) no longer blocks. `until` is capped at the
    /// newest unread item, so a call cannot silence news that has not appeared yet.
    async fn mark_news_read(
        &self,
        until: i64,
        #[zbus(signal_emitter)] emitter: SignalEmitter<'_>,
    ) -> zbus::fdo::Result<()> {
        let newest = self.lock().unread.iter().map(|i| i.published).max().unwrap_or(0);
        let token = until.min(newest).max(self.read_token().await);
        write_number(&self.state_dir, &self.token_file(), token)
            .await
            .map_err(|e| zbus::fdo::Error::IOError(e.to_string()))?;
        self.lock().unread.retain(|i| i.published > token);
        self.save().await;
        self.news_changed(&emitter).await.logged("emit news_changed");
        self.news_blocks_system_changed(&emitter).await.logged("emit news_blocks_system_changed");
        Ok(())
    }
}

const SAVED: &str = "last-check.json";
/// The private copy of the package databases, in the cache.
const DB: &str = "checkup-db";

pub async fn helper_proxy(system: &Connection) -> zbus::Result<zbus::Proxy<'static>> {
    zbus::Proxy::new_owned(
        system.clone(),
        "org.andromeda.UpdateHelper1",
        "/org/andromeda/UpdateHelper1",
        "org.andromeda.UpdateHelper1",
    )
    .await
}

/// The saved result, or nothing when a package was installed or a database synced after it: its list is stale then.
fn load(file: &Path, watches: &[Watch]) -> Option<State> {
    let saved: Saved =
        serde_json::from_slice(&std::fs::read(file).ok()?).inspect_err(|e| log::warn!("saved result: {e}")).ok()?;
    let checked = UNIX_EPOCH + Duration::from_secs(u64::try_from(saved.last_check).ok()?);
    let changed = |watch: &Watch| {
        std::fs::metadata(watch.dir).and_then(|dir| dir.modified()).is_ok_and(|modified| modified > checked)
    };
    if watches.iter().any(changed) {
        return None;
    }
    Some(State {
        updates: saved.updates,
        unread: saved.unread,
        news_known: saved.news_known,
        last_check: saved.last_check,
        errors: saved.errors,
        sources: saved.sources,
        channel: saved.channel,
        waiting_for_stable: saved.waiting_for_stable,
        ..State::default()
    })
}

/// The number in a state file; 0 when it is missing or not a number.
async fn read_number(file: &Path) -> i64 {
    match tokio::fs::read_to_string(file).await {
        Ok(text) => text.trim().parse().unwrap_or(0),
        Err(_) => 0,
    }
}

/// Replaced whole: a file cut short would read as 0 or as another number.
async fn write_number(dir: &Path, file: &Path, value: i64) -> std::io::Result<()> {
    tokio::fs::create_dir_all(dir).await?;
    let part = file.with_extension("part");
    tokio::fs::write(&part, value.to_string()).await?;
    tokio::fs::File::open(&part).await?.sync_all().await?;
    tokio::fs::rename(&part, file).await
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_saved_result_survives_a_restart_until_a_package_changes() -> anyhow::Result<()> {
        let dir = std::env::temp_dir().join(format!("andromeda-update-{}", std::process::id()));
        let db = dir.join("db");
        std::fs::create_dir_all(&db)?;
        let file = dir.join(SAVED);
        let watch =
            [Watch { dir: Box::leak(db.to_string_lossy().into_owned().into_boxed_str()), names: &[], suffix: "" }];
        let save = |last_check| {
            let row: Row = ("system".into(), "linux".into(), "1".into(), "2".into(), 3);
            let saved = Saved {
                last_check,
                updates: vec![row],
                unread: vec![],
                news_known: true,
                errors: vec![],
                sources: vec![],
                channel: None,
                waiting_for_stable: false,
            };
            anyhow::Ok(std::fs::write(&file, serde_json::to_vec(&saved)?)?)
        };
        save(now() + 60)?;
        assert!(load(&file, &watch).is_some_and(|s| s.last_check > 0 && s.updates.len() == 1 && s.news_known));
        save(now() - 60)?;
        assert!(load(&file, &watch).is_none(), "the package database changed after the check");
        std::fs::remove_dir_all(&dir)?;
        Ok(())
    }

    #[tokio::test]
    async fn what_was_installed_leaves_the_list_without_a_check() {
        let update = Update::new("/nowhere".into(), "/nowhere".into());
        let package =
            |name: &str| packages::Update { name: name.into(), old: "1".into(), new: "2".into(), size: 0, ours: false };
        assert!(!update.relist(async { Ok((vec![package("mesa")], vec![])) }).await, "no check yet");
        {
            let mut state = update.lock();
            state.last_check = 5;
            for (group, name) in [("system", "linux"), ("system", "mesa"), ("andromeda", "shell"), ("apps", "a.b.C")] {
                state.updates.push((group.into(), name.into(), "1".into(), "2".into(), 0));
            }
        }
        assert!(!update.relist(async { Err(anyhow::anyhow!("no database")) }).await);
        assert_eq!(update.lock().updates.len(), 4);
        assert!(update.relist(async { Ok((vec![package("mesa")], vec![])) }).await);
        let left: Vec<String> = update.lock().updates.iter().map(|row| row.1.clone()).collect();
        assert_eq!(left, ["a.b.C", "mesa"]);
        assert_eq!(update.lock().last_check, 5);
        let state = update.state.clone();
        let during = async move {
            drop(CheckGuard::begin(&state, false));
            Ok((vec![], vec![]))
        };
        assert!(!update.relist(during).await, "that check knows better");
        assert_eq!(update.lock().updates.len(), 2);
    }

    #[test]
    fn a_notice_from_the_future_does_not_silence_the_next() {
        assert!(notified_lately(1_000_000, 1_000_060));
        assert!(!notified_lately(1_000_000, 1_000_000 + 20 * 3600));
        assert!(!notified_lately(1_000_060, 1_000_000));
    }

    #[tokio::test]
    async fn a_number_is_replaced_and_never_cut_short() -> std::io::Result<()> {
        let dir = std::env::temp_dir().join(format!("andromeda-number-{}", std::process::id()));
        let file = dir.join("n");
        write_number(&dir, &file, 12).await?;
        tokio::fs::hard_link(&file, dir.join("before")).await?;
        write_number(&dir, &file, 345).await?;
        assert_eq!((read_number(&file).await, read_number(&dir.join("before")).await), (345, 12));
        tokio::fs::remove_dir_all(&dir).await
    }

    #[test]
    fn failures_get_a_reason_a_person_can_act_on() {
        for (message, word) in [
            ("system: timed out", "timeout"),
            ("checkupdates (pacman-contrib): No such file or directory (os error 2)", "tool"),
            ("checkupdates: ==> ERROR: Cannot fetch updates", "network"),
            ("https://archlinux.org/feeds/news/: io: failed to lookup address: dns", "network"),
            ("error: unable to lock database", "busy"),
            ("unexpected answer", "other"),
        ] {
            assert_eq!(reason(message), word, "{message}");
        }
    }

    #[test]
    fn check_after_panicked_check_is_accepted() {
        let state = Arc::new(Mutex::new(State::default()));
        let Some(guard) = CheckGuard::begin(&state, true) else {
            panic!("the first check must begin");
        };
        assert!(CheckGuard::begin(&state, false).is_none());
        let panicked = std::thread::spawn(move || {
            let _guard = guard;
            panic!("check failed");
        })
        .join();
        assert!(panicked.is_err());
        assert!(CheckGuard::begin(&state, false).is_some());
    }
}
