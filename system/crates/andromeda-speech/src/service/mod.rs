//! `org.andromeda.Speech1`: who may call, which ids are theirs, the models and the signals. The contract is
//! `system/data/org.andromeda.Speech1.xml`.

mod audio;
mod caller;
mod engine;
mod listen;
mod speak;
mod timeline;
mod transcript;

use crate::models::{FOLDER, Kind, Model};
use andromeda_models::{self as models, Failure, State as Files};
use andromeda_rt::Shutdown;
use anyhow::Result;
use audio::{Monitor, Source};
use engine::{Engine, WeakEngine};
use futures_util::StreamExt;
use std::collections::{HashMap, HashSet};
use std::ffi::OsString;
use std::ops::Range;
use std::path::PathBuf;
use std::sync::atomic::{AtomicBool, AtomicU64, Ordering};
use std::sync::{Arc, Mutex, MutexGuard, PoisonError};
use std::time::{Duration, Instant};
use tokio::sync::mpsc;
use zbus::Connection;
use zbus::fdo::DBusProxy;
use zbus::message::Header;
use zbus::names::{BusName, OwnedUniqueName};
use zbus::object_server::{ResponseDispatchListener, ResponseDispatchNotifier, SignalEmitter};

const NAME: &str = "org.andromeda.Speech1";
const PATH: &str = "/org/andromeda/Speech1";
const LONGEST_TEXT: usize = 100_000;
const RATES: std::ops::RangeInclusive<f64> = 0.5..=3.0;
const PROGRESS: Duration = Duration::from_millis(250);
/// A download that gets nothing for this long has lost its server.
const STALL: Duration = Duration::from_secs(60);

pub struct Config {
    /// What runs as `<program> child <kind> <model folder>`.
    pub program: Vec<OsString>,
    /// Binaries trusted beside the installed ones, for dev and test runs.
    pub trusted: Vec<PathBuf>,
    pub idle_exit: Duration,
}

#[derive(Debug, zbus::DBusError)]
#[zbus(prefix = "org")]
pub enum Error {
    #[zbus(error)]
    ZBus(zbus::Error),
    #[zbus(name = "andromeda.Speech1.Error.NotAllowed")]
    NotAllowed(String),
    #[zbus(name = "andromeda.Speech1.Error.NoModel")]
    NoModel(String),
    #[zbus(name = "andromeda.Speech1.Error.TooLong")]
    TooLong(String),
    #[zbus(name = "andromeda.Speech1.Error.NoSource")]
    NoSource(String),
    #[zbus(name = "freedesktop.DBus.Error.InvalidArgs")]
    InvalidArgs(String),
    #[zbus(name = "freedesktop.DBus.Error.Failed")]
    Failed(String),
}

fn invalid(what: impl Into<String>) -> Error {
    Error::InvalidArgs(what.into())
}

fn failed(what: impl std::fmt::Display) -> Error {
    Error::Failed(what.to_string())
}

/// Why an id ended.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Reason {
    Done,
    Stopped,
    Replaced,
    NoSource,
    Failed,
}

impl Reason {
    fn name(self) -> &'static str {
        match self {
            Self::Done => "done",
            Self::Stopped => "stopped",
            Self::Replaced => "replaced",
            Self::NoSource => "no-source",
            Self::Failed => "failed",
        }
    }
}

/// What the owner of an id, or the service, tells its task.
#[derive(Clone, Copy, Debug)]
pub enum Control {
    Pause,
    Resume,
    Skip(i32),
    Rate(f32),
    End(Reason),
    /// The owner left the bus: the id ends and nobody is told.
    Gone,
}

/// The owner of an id, to whom alone its signals go.
#[derive(Clone)]
pub struct Client {
    conn: Connection,
    name: OwnedUniqueName,
}

impl Client {
    fn emitter(&self) -> Option<SignalEmitter<'_>> {
        let emitter = SignalEmitter::new(&self.conn, PATH).ok()?;
        Some(emitter.set_destination(BusName::Unique(self.name.as_ref())))
    }

    async fn sentence(&self, id: u32, range: &Range<usize>) {
        if let Some(to) = self.emitter() {
            logged(Speech::sentence(&to, id, range.start as u32, range.end as u32).await);
        }
    }

    async fn word(&self, id: u32, range: &Range<usize>) {
        if let Some(to) = self.emitter() {
            logged(Speech::word(&to, id, range.start as u32, range.end as u32).await);
        }
    }

    async fn heard(&self, id: u32, text: &str, last: bool) {
        if let Some(to) = self.emitter() {
            logged(Speech::heard(&to, id, text, last).await);
        }
    }

    async fn level(&self, id: u32, level: f32) {
        if let Some(to) = self.emitter() {
            // Two decimals, not the float's own.
            logged(Speech::level(&to, id, (f64::from(level) * 100.0).round() / 100.0).await);
        }
    }

    async fn ended(&self, id: u32, reason: Reason) {
        if let Some(to) = self.emitter() {
            logged(Speech::ended(&to, id, reason.name()).await);
        }
    }
}

fn logged(sent: zbus::Result<()>) {
    if let Err(error) = sent {
        log::warn!("signal: {error}");
    }
}

/// An id that runs.
struct Session {
    id: u32,
    owner: OwnedUniqueName,
    control: mpsc::UnboundedSender<Control>,
}

impl Session {
    fn tell(&self, control: Control) {
        // A task that ended meanwhile takes nothing.
        let _ = self.control.send(control);
    }
}

#[derive(Clone)]
struct Download {
    cancel: Arc<AtomicBool>,
    loaded: Arc<AtomicU64>,
}

struct Registry {
    last_id: u32,
    speak: Option<Session>,
    listens: HashMap<Source, Session>,
    downloads: HashMap<String, Download>,
    /// Models whose checksum was found wrong.
    broken: HashSet<String>,
    /// The last call, or the end of the last id or download.
    active: Instant,
}

impl Registry {
    fn new() -> Self {
        Self {
            last_id: 0,
            speak: None,
            listens: HashMap::new(),
            downloads: HashMap::new(),
            broken: HashSet::new(),
            active: Instant::now(),
        }
    }

    fn next_id(&mut self) -> u32 {
        self.last_id = self.last_id.checked_add(1).unwrap_or(1);
        self.last_id
    }

    /// Nothing runs and nothing was asked for `limit`: the service goes.
    fn idle(&self, now: Instant, limit: Duration) -> bool {
        self.speak.is_none()
            && self.listens.is_empty()
            && self.downloads.is_empty()
            && now.duration_since(self.active) >= limit
    }

    /// The ids of `owner`, or with `id` only that one, among them.
    fn owned(&self, owner: &str, id: u32) -> Option<&Session> {
        self.speak.iter().chain(self.listens.values()).find(|s| s.id == id && s.owner.as_str() == owner)
    }
}

pub struct Shared {
    conn: Connection,
    config: Config,
    models: Vec<Model>,
    root: PathBuf,
    registry: Mutex<Registry>,
    /// The loaded voice stays for the next text; a listening model goes with its last listener.
    voice: tokio::sync::Mutex<Option<(String, Engine)>>,
    listeners: tokio::sync::Mutex<HashMap<String, WeakEngine>>,
}

impl Shared {
    fn registry(&self) -> MutexGuard<'_, Registry> {
        self.registry.lock().unwrap_or_else(PoisonError::into_inner)
    }

    /// The running child of `model`, started when there is none.
    async fn engine(&self, kind: Kind, model: &Model) -> Result<Engine> {
        let folder = self.root.join(&model.name);
        match kind {
            Kind::Voice => {
                let mut voice = self.voice.lock().await;
                if let Some((name, engine)) = voice.as_ref()
                    && *name == model.name
                    && engine.alive()
                {
                    return Ok(engine.clone());
                }
                *voice = None;
                let engine = Engine::start(&self.config.program, kind, &folder).await?;
                *voice = Some((model.name.clone(), engine.clone()));
                Ok(engine)
            }
            Kind::Listen => {
                let mut listeners = self.listeners.lock().await;
                if let Some(engine) = listeners.get(&model.name).and_then(WeakEngine::upgrade) {
                    return Ok(engine);
                }
                let engine = Engine::start(&self.config.program, kind, &folder).await?;
                listeners.insert(model.name.clone(), engine.downgrade());
                Ok(engine)
            }
        }
    }

    fn speak_ended(&self, id: u32) {
        let mut registry = self.registry();
        if registry.speak.as_ref().is_some_and(|s| s.id == id) {
            registry.speak = None;
        }
        registry.active = Instant::now();
    }

    fn listen_ended(&self, id: u32) {
        let mut registry = self.registry();
        registry.listens.retain(|_, s| s.id != id);
        registry.active = Instant::now();
    }

    /// Ends every id of a caller that left the bus.
    fn left(&self, name: &str) {
        let registry = self.registry();
        for session in registry.speak.iter().chain(registry.listens.values()) {
            if session.owner.as_str() == name {
                session.tell(Control::Gone);
            }
        }
    }

    fn model(&self, name: &str) -> Result<&Model, Error> {
        self.models.iter().find(|m| m.name == name).ok_or_else(|| invalid(format!("no model {name:?}")))
    }

    /// The state the caller sees, and the bytes of the model that are here.
    fn state(&self, model: &Model) -> (&'static str, u64) {
        let (download, broken) = {
            let registry = self.registry();
            (registry.downloads.get(&model.name).cloned(), registry.broken.contains(&model.name))
        };
        if let Some(download) = download {
            return ("loading", download.loaded.load(Ordering::Relaxed));
        }
        match models::state(&self.root, model) {
            Files::Absent => ("absent", 0),
            Files::Broken => ("broken", 0),
            Files::Ready if broken => ("broken", 0),
            Files::Ready => ("ready", model.size()),
        }
    }

    async fn changed(&self, name: &str, state: &str, loaded: u64, reason: &str) {
        match SignalEmitter::new(&self.conn, PATH) {
            Ok(all) => logged(Speech::model_changed(&all, name, state, loaded, reason).await),
            Err(error) => log::warn!("signal: {error}"),
        }
    }

    /// The model to use: the one asked for by `name`, else a ready one of `kind`, of `language` if there is one. A
    /// voice of another language still reads; a listening model must know the language. Its checksum is checked.
    async fn pick(&self, kind: Kind, name: &str, language: &str) -> Result<Model, Error> {
        let ready = |m: &&Model| m.about.kind == kind && self.state(m).0 == "ready";
        let found = if name.is_empty() {
            let spoken = self.models.iter().filter(ready).find(|m| m.about.speaks(language));
            spoken.or_else(|| self.models.iter().filter(ready).find(|_| kind == Kind::Voice))
        } else {
            self.models.iter().filter(ready).find(|m| m.name == name)
        };
        let model = found.cloned().ok_or_else(|| Error::NoModel(format!("no {} model is ready", kind.name())))?;
        let (root, checked) = (self.root.clone(), model.clone());
        let right = tokio::task::spawn_blocking(move || models::verify(&root, &checked))
            .await
            .map_err(failed)?
            .map_err(failed)?;
        if !right {
            self.registry().broken.insert(model.name.clone());
            self.changed(&model.name, "broken", 0, "checksum").await;
            return Err(Error::NoModel(format!("the checksum of {} is wrong", model.name)));
        }
        Ok(model)
    }

    fn start_download(self: &Arc<Self>, model: Model) -> Option<Download> {
        let download = Download { cancel: Arc::new(AtomicBool::new(false)), loaded: Arc::new(AtomicU64::new(0)) };
        let mut registry = self.registry();
        if registry.downloads.contains_key(&model.name) {
            return None;
        }
        registry.downloads.insert(model.name.clone(), download.clone());
        drop(registry);
        tokio::spawn(self.clone().download(model, download.clone()));
        Some(download)
    }

    /// Runs one download and tells how it goes, until it ends or `Remove` takes it away.
    async fn download(self: Arc<Self>, model: Model, download: Download) {
        self.changed(&model.name, "loading", 0, "").await;
        let (root, wanted, work) = (self.root.clone(), model.clone(), download.clone());
        let mut worker = tokio::task::spawn_blocking(move || {
            models::download(&root, &wanted, &work.cancel, &|got| work.loaded.store(got, Ordering::Relaxed))
        });
        let mut told = 0;
        let mut moved = Instant::now();
        let mut tick = tokio::time::interval(PROGRESS);
        let result = loop {
            tokio::select! {
                result = &mut worker => break result.unwrap_or(Err(Failure::Failed)),
                _ = tick.tick() => {
                    if download.cancel.load(Ordering::Relaxed) {
                        return;
                    }
                    let loaded = download.loaded.load(Ordering::Relaxed);
                    if loaded != told {
                        (told, moved) = (loaded, Instant::now());
                        self.changed(&model.name, "loading", loaded, "").await;
                    } else if moved.elapsed() >= STALL {
                        // The thread is left in its read; its file is its own and goes when the read ends.
                        download.cancel.store(true, Ordering::Relaxed);
                        break Err(Failure::Offline);
                    }
                }
            }
        };
        {
            let mut registry = self.registry();
            let mine = registry.downloads.get(&model.name).is_some_and(|d| Arc::ptr_eq(&d.cancel, &download.cancel));
            if !mine {
                return;
            }
            registry.downloads.remove(&model.name);
            registry.active = Instant::now();
            if result.is_ok() {
                registry.broken.remove(&model.name);
            }
        }
        match result {
            Ok(()) => self.changed(&model.name, "ready", model.size(), "").await,
            Err(failure) => {
                let (state, loaded) = self.state(&model);
                self.changed(&model.name, state, loaded, failure.reason()).await;
            }
        }
    }
}

/// The language part of the user's locale, `en` without one.
fn user_language() -> String {
    let locale = ["LC_ALL", "LC_MESSAGES", "LANG"]
        .iter()
        .find_map(|name| std::env::var(name).ok().filter(|v| !v.is_empty()))
        .unwrap_or_default();
    primary(&locale)
}

/// `pt` of `pt-BR` or `pt_BR.UTF-8`.
fn primary(tag: &str) -> String {
    let language = tag.split(['-', '_', '.', '@']).next().unwrap_or_default().to_ascii_lowercase();
    if matches!(language.as_str(), "" | "c" | "posix") { "en".into() } else { language }
}

fn rate_of(rate: f64) -> Result<f32, Error> {
    if RATES.contains(&rate) { Ok(rate as f32) } else { Err(invalid("rate is 0.5 to 3.0")) }
}

/// Runs `task` once the reply that names its id is on the way, so no signal of an id comes before the id.
fn after_reply(listener: ResponseDispatchListener, task: impl Future<Output = ()> + Send + 'static) {
    tokio::spawn(async move {
        listener.await;
        task.await;
    });
}

struct Speech(Arc<Shared>);

impl Speech {
    /// The caller, when it may call.
    async fn caller(&self, header: &Header<'_>) -> Result<OwnedUniqueName, Error> {
        let name = caller::check(&self.0.conn, header, &self.0.config.trusted)
            .await
            .ok_or_else(|| Error::NotAllowed("only Andromeda's own programs may use speech".into()))?;
        self.0.registry().active = Instant::now();
        Ok(name)
    }

    /// Sends `control` to the caller's id `id`. An id that ended, or is another's, takes nothing.
    async fn control(&self, header: &Header<'_>, id: u32, control: Control) -> Result<(), Error> {
        let owner = self.caller(header).await?;
        if let Some(session) = self.0.registry().owned(&owner, id) {
            session.tell(control);
        }
        Ok(())
    }

    /// Ends a session whose owner left the bus while its call ran.
    async fn check_still_there(&self, owner: &OwnedUniqueName) {
        let Ok(bus) = DBusProxy::new(&self.0.conn).await else { return };
        if matches!(bus.name_has_owner(BusName::Unique(owner.as_ref())).await, Ok(false)) {
            self.0.left(owner);
        }
    }
}

#[zbus::interface(name = "org.andromeda.Speech1")]
impl Speech {
    #[zbus(out_args("id"))]
    async fn speak(
        &self,
        text: String,
        voice: String,
        rate: f64,
        #[zbus(header)] header: Header<'_>,
    ) -> Result<ResponseDispatchNotifier<u32>, Error> {
        let owner = self.caller(&header).await?;
        if text.chars().nth(LONGEST_TEXT).is_some() {
            return Err(Error::TooLong(format!("over {LONGEST_TEXT} characters")));
        }
        let rate = rate_of(rate)?;
        let voice = self.0.pick(Kind::Voice, &voice, &user_language()).await?;
        let (control, receiver) = mpsc::unbounded_channel();
        let id = {
            let mut registry = self.0.registry();
            let id = registry.next_id();
            if let Some(running) = registry.speak.replace(Session { id, owner: owner.clone(), control }) {
                running.tell(Control::End(Reason::Replaced));
            }
            id
        };
        let client = Client { conn: self.0.conn.clone(), name: owner.clone() };
        let (notifier, listener) = ResponseDispatchNotifier::new(id);
        let job = speak::Job { id, client, text, rate, voice };
        after_reply(listener, speak::run(self.0.clone(), job, receiver));
        self.check_still_there(&owner).await;
        Ok(notifier)
    }

    async fn pause(&self, id: u32, #[zbus(header)] header: Header<'_>) -> Result<(), Error> {
        self.control(&header, id, Control::Pause).await
    }

    async fn resume(&self, id: u32, #[zbus(header)] header: Header<'_>) -> Result<(), Error> {
        self.control(&header, id, Control::Resume).await
    }

    async fn skip(&self, id: u32, sentences: i32, #[zbus(header)] header: Header<'_>) -> Result<(), Error> {
        self.control(&header, id, Control::Skip(sentences)).await
    }

    async fn set_rate(&self, id: u32, rate: f64, #[zbus(header)] header: Header<'_>) -> Result<(), Error> {
        let rate = rate_of(rate);
        match rate {
            Ok(rate) => self.control(&header, id, Control::Rate(rate)).await,
            // A caller that may not call learns that first.
            Err(error) => self.caller(&header).await.and(Err(error)),
        }
    }

    async fn stop(&self, id: u32, #[zbus(header)] header: Header<'_>) -> Result<(), Error> {
        self.control(&header, id, Control::End(Reason::Stopped)).await
    }

    #[zbus(out_args("id"))]
    async fn listen(
        &self,
        source: String,
        language: String,
        #[zbus(header)] header: Header<'_>,
    ) -> Result<ResponseDispatchNotifier<u32>, Error> {
        let owner = self.caller(&header).await?;
        let source = match source.as_str() {
            "computer" => Source::Computer,
            "microphone" => Source::Microphone,
            _ => return Err(invalid("source is \"computer\" or \"microphone\"")),
        };
        let language = if language.is_empty() { user_language() } else { primary(&language) };
        let model = self.0.pick(Kind::Listen, "", &language).await?;
        let no_source = |error: anyhow::Error| {
            log::warn!("no source: {error:#}");
            Error::NoSource("PipeWire has nothing to hear".into())
        };
        let mut monitor = Monitor::start().map_err(no_source)?;
        let mut graph = audio::Graph::default();
        let first = tokio::time::timeout(Duration::from_secs(5), monitor.next())
            .await
            .map_err(|e| no_source(e.into()))?
            .map_err(no_source)?;
        graph.apply(&first);
        if !graph.has_source(source) {
            return Err(Error::NoSource("there is no such device".into()));
        }
        let (control, receiver) = mpsc::unbounded_channel();
        let id = {
            let mut registry = self.0.registry();
            let id = registry.next_id();
            if let Some(running) = registry.listens.insert(source, Session { id, owner: owner.clone(), control }) {
                running.tell(Control::End(Reason::Replaced));
            }
            id
        };
        let client = Client { conn: self.0.conn.clone(), name: owner.clone() };
        let (notifier, listener) = ResponseDispatchNotifier::new(id);
        let job = listen::Job { id, client, source, model, monitor, graph };
        after_reply(listener, listen::run(self.0.clone(), job, receiver));
        self.check_still_there(&owner).await;
        Ok(notifier)
    }

    #[zbus(out_args("models"))]
    async fn models(
        &self,
        #[zbus(header)] header: Header<'_>,
    ) -> Result<Vec<(String, String, String, String, String, String, u64, String, u64)>, Error> {
        self.caller(&header).await?;
        Ok(self
            .0
            .models
            .iter()
            .map(|model| {
                let (state, loaded) = self.0.state(model);
                (
                    model.name.clone(),
                    model.about.kind.name().into(),
                    model.about.language.clone(),
                    model.title.clone(),
                    model.licence.clone(),
                    model.author.clone(),
                    model.size(),
                    state.into(),
                    loaded,
                )
            })
            .collect())
    }

    async fn download(&self, name: String, #[zbus(header)] header: Header<'_>) -> Result<(), Error> {
        self.caller(&header).await?;
        let model = self.0.model(&name)?.clone();
        match self.0.state(&model) {
            ("ready", loaded) => self.0.changed(&name, "ready", loaded, "").await,
            _ => drop(self.0.start_download(model)),
        }
        Ok(())
    }

    async fn remove(&self, name: String, #[zbus(header)] header: Header<'_>) -> Result<(), Error> {
        self.caller(&header).await?;
        let model = self.0.model(&name)?.clone();
        {
            let mut registry = self.0.registry();
            if let Some(download) = registry.downloads.remove(&name) {
                download.cancel.store(true, Ordering::Relaxed);
            }
            registry.broken.remove(&name);
        }
        let mut voice = self.0.voice.lock().await;
        if voice.as_ref().is_some_and(|(loaded, _)| *loaded == name) {
            *voice = None;
        }
        drop(voice);
        models::remove(&self.0.root, &model).map_err(failed)?;
        self.0.changed(&name, "absent", 0, "").await;
        Ok(())
    }

    #[zbus(signal)]
    async fn sentence(to: &SignalEmitter<'_>, id: u32, start: u32, end: u32) -> zbus::Result<()>;

    #[zbus(signal)]
    async fn word(to: &SignalEmitter<'_>, id: u32, start: u32, end: u32) -> zbus::Result<()>;

    #[zbus(signal)]
    async fn heard(to: &SignalEmitter<'_>, id: u32, text: &str, r#final: bool) -> zbus::Result<()>;

    #[zbus(signal)]
    async fn level(to: &SignalEmitter<'_>, id: u32, level: f64) -> zbus::Result<()>;

    #[zbus(signal)]
    async fn ended(to: &SignalEmitter<'_>, id: u32, reason: &str) -> zbus::Result<()>;

    #[zbus(signal)]
    async fn model_changed(
        to: &SignalEmitter<'_>,
        name: &str,
        state: &str,
        loaded: u64,
        reason: &str,
    ) -> zbus::Result<()>;
}

pub async fn serve(config: Config, shutdown: Shutdown) -> Result<()> {
    let models = models::shipped(FOLDER)?;
    let root = models::data_dir(FOLDER)?;
    let conn = Connection::session().await?;
    let idle = config.idle_exit;
    let shared = Arc::new(Shared {
        conn: conn.clone(),
        config,
        models,
        root,
        registry: Mutex::new(Registry::new()),
        voice: tokio::sync::Mutex::new(None),
        listeners: tokio::sync::Mutex::new(HashMap::new()),
    });
    // Watching starts before the name is taken, so no caller can leave unseen.
    let mut owners = DBusProxy::new(&conn).await?.receive_name_owner_changed().await?;
    conn.object_server().at(PATH, Speech(shared.clone())).await?;
    conn.request_name(NAME).await?;
    log::info!("serving {NAME}");

    let mut tick = tokio::time::interval(Duration::from_secs(1).min(idle));
    loop {
        tokio::select! {
            () = shutdown.cancelled() => return Ok(()),
            change = owners.next() => {
                let Some(change) = change else { anyhow::bail!("the bus closed") };
                let change = change.args()?;
                if change.new_owner.is_none() && change.name.starts_with(':') {
                    shared.left(&change.name);
                }
            }
            _ = tick.tick() => {
                if shared.registry().idle(Instant::now(), idle) {
                    log::info!("idle; exiting");
                    return Ok(());
                }
            }
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn session(id: u32, owner: &str) -> Session {
        let (control, _) = mpsc::unbounded_channel();
        Session { id, owner: OwnedUniqueName::try_from(owner).unwrap(), control }
    }

    #[test]
    fn the_service_goes_only_when_nothing_has_run_for_the_whole_wait() {
        let start = Instant::now();
        let limit = Duration::from_secs(60);
        let mut registry = Registry::new();
        registry.active = start;
        assert!(!registry.idle(start + Duration::from_secs(59), limit));
        assert!(registry.idle(start + limit, limit));
        registry.listens.insert(Source::Microphone, session(1, ":1.1"));
        assert!(!registry.idle(start + 2 * limit, limit));
        registry.listens.clear();
        let download = Download { cancel: Arc::new(AtomicBool::new(false)), loaded: Arc::new(AtomicU64::new(0)) };
        registry.downloads.insert("voice".into(), download);
        assert!(!registry.idle(start + 2 * limit, limit));
    }

    #[test]
    fn an_id_is_its_owners_alone() {
        let mut registry = Registry::new();
        registry.speak = Some(session(1, ":1.1"));
        registry.listens.insert(Source::Computer, session(2, ":1.2"));
        let owned = |owner, id| registry.owned(owner, id).map(|s| s.id);
        assert_eq!((owned(":1.1", 1), owned(":1.2", 2)), (Some(1), Some(2)));
        assert_eq!((owned(":1.2", 1), owned(":1.1", 2), owned(":1.1", 3)), (None, None, None));
    }

    #[test]
    fn a_language_tag_is_compared_by_its_language() {
        for (tag, language) in [("en-GB", "en"), ("pt_BR.UTF-8", "pt"), ("C.UTF-8", "en"), ("", "en"), ("de", "de")] {
            assert_eq!(primary(tag), language, "{tag}");
        }
    }
}
