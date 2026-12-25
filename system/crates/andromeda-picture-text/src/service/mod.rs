//! `org.andromeda.PictureText1`: who may call, which ids are theirs, the models and the signals. The contract is
//! `system/data/org.andromeda.PictureText1.xml`. Neither pixels nor text are logged or written to disk.

mod engine;
mod job;
pub mod memory;

use crate::child::THREADS;
use crate::geom::Quad;
use crate::models::{About, FOLDER, Model};
use crate::proto::{PIECE, Reading, Reply, Request};
use crate::script::Script;
use andromeda_models::{self as models, State as Files};
use andromeda_rt::Shutdown;
use andromeda_service::caller;
use andromeda_service::store::{Announce, Store};
use anyhow::Result;
use engine::{Engine, Event, Feed};
use futures_util::StreamExt;
use job::Job;
use memory::{LARGEST, Pixels, Refused};
use std::collections::BTreeMap;
use std::ffi::OsString;
use std::path::PathBuf;
use std::sync::Arc;
use std::time::{Duration, Instant};
use tokio::sync::{mpsc, oneshot};
use zbus::fdo::DBusProxy;
use zbus::message::Header;
use zbus::names::{BusName, OwnedUniqueName};
use zbus::object_server::{ResponseDispatchListener, ResponseDispatchNotifier, SignalEmitter};
use zbus::{Connection, OwnedFd};

const NAME: &str = "org.andromeda.PictureText1";
const PATH: &str = "/org/andromeda/PictureText1";
/// The pictures of one caller at once.
const MOST_JOBS: usize = 4;
/// Between two `Lines` of an id: at most 20 a second.
const BETWEEN_LINES: Duration = Duration::from_millis(50);

pub struct Config {
    /// What runs as `<program> child <shipped folder> <downloads folder>`.
    pub program: Vec<OsString>,
    /// Binaries trusted beside the installed ones, for dev and test runs.
    pub trusted: Vec<PathBuf>,
    pub idle_exit: Duration,
    /// How long the child may work on one picture.
    pub limit: Duration,
}

#[derive(Debug, zbus::DBusError)]
#[zbus(prefix = "org")]
pub enum Error {
    #[zbus(error)]
    ZBus(zbus::Error),
    #[zbus(name = "andromeda.PictureText1.Error.NotAllowed")]
    NotAllowed(String),
    #[zbus(name = "andromeda.PictureText1.Error.TooLarge")]
    TooLarge(String),
    #[zbus(name = "andromeda.PictureText1.Error.BadPicture")]
    BadPicture(String),
    #[zbus(name = "andromeda.PictureText1.Error.Busy")]
    Busy(String),
    #[zbus(name = "andromeda.PictureText1.Error.Included")]
    Included(String),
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
enum Reason {
    Done,
    Stopped,
    Failed,
}

impl Reason {
    fn name(self) -> &'static str {
        match self {
            Self::Done => "done",
            Self::Stopped => "stopped",
            Self::Failed => "failed",
        }
    }
}

type Corners = (i32, i32, i32, i32, i32, i32, i32, i32);
type Words = Vec<(u32, u32, Corners)>;

fn corners(quad: &Quad) -> Corners {
    let [[ax, ay], [bx, by], [cx, cy], [dx, dy]] = quad.map(|p| p.map(|v| v.round() as i32));
    (ax, ay, bx, by, cx, cy, dx, dy)
}

/// `ModelChanged`, which every caller hears.
struct Changes(Connection);

impl Announce for Changes {
    async fn model_changed(&self, name: &str, state: &str, loaded: u64, reason: &str) {
        match SignalEmitter::new(&self.0, PATH) {
            Ok(all) => logged(PictureText::model_changed(&all, name, state, loaded, reason).await),
            Err(error) => log::warn!("signal: {error}"),
        }
    }
}

fn logged(sent: zbus::Result<()>) {
    if let Err(error) = sent {
        log::warn!("signal: {error}");
    }
}

/// What the methods ask of the task that owns the pictures.
enum Command {
    /// A new id, whose work starts with `Start`, once the caller knows it.
    Reserve {
        owner: OwnedUniqueName,
        pixels: Pixels,
        ready: Vec<Script>,
        here: Vec<Script>,
        reply: oneshot::Sender<Result<u32, Error>>,
    },
    Start(u32),
    Focus {
        id: u32,
        owner: OwnedUniqueName,
        focus: [f32; 4],
    },
    Stop {
        id: u32,
        owner: OwnedUniqueName,
        done: oneshot::Sender<()>,
    },
    /// The caller left the bus: its ids end and nobody is told.
    Left(String),
    /// A call that keeps the service.
    Called,
}

/// An id that runs.
struct Entry {
    owner: OwnedUniqueName,
    job: Job,
    width: u32,
    height: u32,
    /// The picture, until it goes to the child.
    waiting: Option<Pixels>,
    started: bool,
    detected: bool,
    /// Lines the child reads right now.
    reading: usize,
    /// Set by each `Read` and `Focus`: the latest goes first.
    touched: u64,
    /// The time the child has worked on it, without the stretch that runs since `since`.
    worked: Duration,
    since: Option<Instant>,
    /// Settled lines that have not been told.
    untold: Vec<(u32, Reading)>,
    told: Option<Instant>,
}

impl Entry {
    fn open(&self) -> bool {
        self.waiting.is_none()
    }

    fn pixels(&self) -> u64 {
        u64::from(self.width) * u64::from(self.height)
    }

    /// Starts or stops its clock after a change.
    fn clock(&mut self, now: Instant) {
        let works = self.open() && (!self.detected || self.reading > 0);
        match (works, self.since) {
            (true, None) => self.since = Some(now),
            (false, Some(since)) => {
                self.worked += now.duration_since(since);
                self.since = None;
            }
            _ => {}
        }
    }

    /// When the child has worked on it for too long.
    fn late(&self, limit: Duration) -> Option<Instant> {
        self.since.map(|since| since + limit.saturating_sub(self.worked))
    }
}

struct Actor {
    conn: Connection,
    config: Config,
    shipped: PathBuf,
    store: Arc<Store<About, Changes>>,
    jobs: BTreeMap<u32, Entry>,
    last_id: u32,
    touches: u64,
    engine: Option<Engine>,
    /// Which child `engine` is; events of an earlier one are stale.
    generation: u64,
    events: mpsc::UnboundedSender<Event>,
    /// The last call, or the end of the last id.
    active: Instant,
}

/// Sends a picture to the child, then asks for its lines.
async fn feed(feed: Feed, id: u32, pixels: Pixels, of: u64, events: mpsc::UnboundedSender<Event>) {
    let pixels = Arc::new(pixels);
    let row = pixels.width as usize * 3;
    let at_once = u32::try_from((PIECE / row).max(1)).unwrap_or(1);
    let mut first = 0;
    while first < pixels.height {
        let count = at_once.min(pixels.height - first);
        let source = pixels.clone();
        let rows = tokio::task::spawn_blocking(move || source.rows(first, count)).await;
        let Ok(Ok(rows)) = rows else {
            log::warn!("a picture could not be read");
            // The service is gone when nobody takes this.
            let _ = events.send(Event { of, reply: Some(Reply::Failed { job: id }) });
            return;
        };
        for piece in rows.chunks(PIECE) {
            if feed.send(&Request::Rows { job: id, data: piece.to_vec() }).await.is_err() {
                return;
            }
        }
        first += count;
    }
    // A child that is gone reports itself, which ends the id.
    if let Err(error) = feed.send(&Request::Detect { job: id }).await {
        log::warn!("{error:#}");
    }
}

impl Actor {
    fn emitter(&self, owner: &OwnedUniqueName) -> Option<SignalEmitter<'static>> {
        let emitter = SignalEmitter::new(&self.conn, PATH).ok()?;
        Some(emitter.set_destination(BusName::Unique(owner.clone().into_inner())))
    }

    fn send(&self, request: &Request) {
        if let Some(engine) = &self.engine {
            engine.send(request);
        }
    }

    fn command(&mut self, command: Command) -> Option<(u32, oneshot::Sender<()>)> {
        self.active = Instant::now();
        match command {
            Command::Reserve { owner, pixels, ready, here, reply } => {
                if self.jobs.values().filter(|e| e.owner == owner).count() >= MOST_JOBS {
                    // A caller that gave the call up takes no answer.
                    let _ = reply.send(Err(Error::Busy(format!("{MOST_JOBS} pictures at once"))));
                    return None;
                }
                self.last_id = self.last_id.checked_add(1).unwrap_or(1);
                let entry = Entry {
                    owner,
                    job: Job::new(ready, here),
                    width: pixels.width,
                    height: pixels.height,
                    waiting: Some(pixels),
                    started: false,
                    detected: false,
                    reading: 0,
                    touched: 0,
                    worked: Duration::ZERO,
                    since: None,
                    untold: Vec::new(),
                    told: None,
                };
                self.jobs.insert(self.last_id, entry);
                if reply.send(Ok(self.last_id)).is_err() {
                    self.jobs.remove(&self.last_id);
                }
            }
            Command::Start(id) => {
                if let Some(entry) = self.jobs.get_mut(&id) {
                    self.touches += 1;
                    entry.started = true;
                    entry.touched = self.touches;
                }
            }
            Command::Focus { id, owner, focus } => {
                if let Some(entry) = self.jobs.get_mut(&id).filter(|e| e.owner == owner) {
                    self.touches += 1;
                    entry.job.focus(focus);
                    entry.touched = self.touches;
                }
            }
            Command::Stop { id, owner, done } => {
                if self.jobs.get(&id).is_some_and(|e| e.owner == owner) {
                    return Some((id, done));
                }
                let _ = done.send(());
            }
            Command::Left(name) => self.left(&name),
            Command::Called => {}
        }
        None
    }

    /// A caller left the bus: its ids end without a signal.
    fn left(&mut self, name: &str) {
        let gone: Vec<u32> = self.jobs.iter().filter(|(_, e)| e.owner.as_str() == name).map(|(&id, _)| id).collect();
        for id in gone {
            if self.jobs.remove(&id).is_some_and(|e| e.open()) {
                self.send(&Request::Close { job: id });
            }
            self.active = Instant::now();
        }
    }

    /// Ends an id with its last signal.
    async fn end(&mut self, id: u32, reason: Reason) {
        let Some(entry) = self.jobs.remove(&id) else { return };
        if entry.open() {
            self.send(&Request::Close { job: id });
        }
        self.active = Instant::now();
        if let Some(to) = self.emitter(&entry.owner) {
            let missing = entry.job.missing();
            logged(PictureText::ended(&to, id, reason.name(), &missing).await);
        }
    }

    /// The child is gone: what it held cannot be read.
    async fn lost(&mut self) {
        self.engine = None;
        self.generation += 1;
        let held: Vec<u32> = self.jobs.iter().filter(|(_, e)| e.open()).map(|(&id, _)| id).collect();
        for id in held {
            self.end(id, Reason::Failed).await;
        }
    }

    async fn event(&mut self, event: Event) {
        if event.of != self.generation {
            return;
        }
        let Some(reply) = event.reply else { return self.lost().await };
        match reply {
            // The reader of the pipe takes it.
            Reply::Ready => {}
            Reply::Found { job: id, lines } => {
                let Some(entry) = self.jobs.get_mut(&id).filter(|e| e.open() && !e.detected) else { return };
                entry.detected = true;
                entry.job.found(lines.iter().map(|&(_, quad)| quad));
                let owner = entry.owner.clone();
                if let Some(to) = self.emitter(&owner) {
                    let lines: Vec<_> =
                        (0u32..).zip(&lines).map(|(number, (block, quad))| (number, *block, corners(quad))).collect();
                    logged(PictureText::found(&to, id, &lines).await);
                }
            }
            Reply::Read { job: id, line, reader, reading } => {
                let Some(entry) = self.jobs.get_mut(&id) else { return };
                entry.reading = entry.reading.saturating_sub(1);
                let settled = entry.job.read(line, reader, reading);
                entry.untold.extend(settled);
            }
            Reply::Failed { job: id } => self.end(id, Reason::Failed).await,
        }
    }

    /// Sends the pictures that wait to the child, as far as their pixels fit beside those it holds.
    async fn open(&mut self) {
        loop {
            let held: u64 = self.jobs.values().filter(|e| e.open()).map(Entry::pixels).sum();
            let next = self.jobs.iter().filter(|(_, e)| e.started && !e.open()).max_by_key(|(_, e)| e.touched);
            let Some((&id, entry)) = next else { return };
            if held > 0 && held + entry.pixels() > LARGEST {
                return;
            }
            let (width, height) = (entry.width, entry.height);
            if self.engine.is_none() {
                self.generation += 1;
                let (program, events) = (&self.config.program, self.events.clone());
                match Engine::start(program, &self.shipped, self.store.root(), self.generation, events) {
                    Ok(engine) => self.engine = Some(engine),
                    Err(error) => {
                        log::warn!("{error:#}");
                        self.end(id, Reason::Failed).await;
                        continue;
                    }
                }
            }
            let pixels = self.jobs.get_mut(&id).and_then(|e| e.waiting.take());
            if let (Some(engine), Some(pixels)) = (&self.engine, pixels) {
                engine.send(&Request::Open { job: id, width, height });
                tokio::spawn(feed(engine.feed(), id, pixels, self.generation, self.events.clone()));
            }
        }
    }

    /// Gives the child lines while it has a thread free, those of the latest picture first.
    fn dispatch(&mut self) {
        let Some(engine) = &self.engine else { return };
        let mut running: usize = self.jobs.values().map(|e| e.reading).sum();
        let mut by_touch: Vec<(&u32, &mut Entry)> = self.jobs.iter_mut().filter(|(_, e)| e.detected).collect();
        by_touch.sort_by_key(|(_, e)| std::cmp::Reverse(e.touched));
        for (&id, entry) in by_touch {
            while running < THREADS {
                let Some((line, reader)) = entry.job.next() else { break };
                engine.send(&Request::Read { job: id, line, reader });
                entry.reading += 1;
                running += 1;
            }
        }
    }

    /// Tells the settled lines whose turn has come, and ends the ids that have nothing left.
    async fn tell(&mut self, now: Instant) {
        let due: Vec<u32> = self
            .jobs
            .iter()
            .filter(|(_, e)| !e.untold.is_empty() && e.told.is_none_or(|told| now >= told + BETWEEN_LINES))
            .map(|(&id, _)| id)
            .collect();
        for id in due {
            let Some(entry) = self.jobs.get_mut(&id) else { continue };
            entry.told = Some(now);
            let mut settled = std::mem::take(&mut entry.untold);
            settled.sort_by_key(|(number, _)| *number);
            let lines: Vec<(u32, String, f64, Words)> = settled
                .into_iter()
                .map(|(number, reading)| {
                    let words = reading.words.iter().map(|w| (w.start, w.end, corners(&w.quad))).collect();
                    // Three decimals, not the float's own.
                    let confidence = (f64::from(reading.confidence) * 1000.0).round() / 1000.0;
                    (number, reading.text, confidence, words)
                })
                .collect();
            let owner = entry.owner.clone();
            if let Some(to) = self.emitter(&owner) {
                logged(PictureText::lines(&to, id, &lines).await);
            }
        }
        let done: Vec<u32> =
            self.jobs.iter().filter(|(_, e)| e.job.done() && e.untold.is_empty()).map(|(&id, _)| id).collect();
        for id in done {
            self.end(id, Reason::Done).await;
        }
    }

    /// Ends what the child has worked on for too long; a child that does that is not trusted with the next one.
    async fn overdue(&mut self, now: Instant) {
        let limit = self.config.limit;
        if self.jobs.values().any(|e| e.late(limit).is_some_and(|late| now >= late)) {
            log::warn!("a picture took too long");
            self.lost().await;
        }
    }

    /// The next time something is due without any message.
    fn wake(&self, now: Instant) -> Instant {
        let idle = self.jobs.is_empty().then(|| {
            let at = self.active + self.config.idle_exit;
            // A download that holds the service past its idle time is asked about again each second.
            if self.store.idle(now, self.config.idle_exit) { at } else { at.max(now + Duration::from_secs(1)) }
        });
        let due = self.jobs.values().flat_map(|e| {
            let told = e.told.filter(|_| !e.untold.is_empty()).map(|told| told + BETWEEN_LINES);
            [told, e.late(self.config.limit)]
        });
        due.flatten().chain(idle).min().unwrap_or(now + Duration::from_secs(3600))
    }

    async fn run(
        mut self,
        mut commands: mpsc::UnboundedReceiver<Command>,
        mut events: mpsc::UnboundedReceiver<Event>,
        shutdown: Shutdown,
    ) -> Result<()> {
        // Watching starts before the name is taken, so no caller can leave unseen.
        let mut owners = DBusProxy::new(&self.conn).await?.receive_name_owner_changed().await?;
        self.conn.request_name(NAME).await?;
        log::info!("serving {NAME}");
        loop {
            self.open().await;
            self.dispatch();
            let now = Instant::now();
            for entry in self.jobs.values_mut() {
                entry.clock(now);
            }
            self.tell(now).await;
            let wake = tokio::time::Instant::from_std(self.wake(now));
            tokio::select! {
                () = shutdown.cancelled() => return Ok(()),
                change = owners.next() => {
                    let Some(change) = change else { anyhow::bail!("the bus closed") };
                    let change = change.args()?;
                    if change.new_owner.is_none() && change.name.starts_with(':') {
                        self.left(&change.name);
                    }
                }
                Some(command) = commands.recv() => {
                    if let Some((id, done)) = self.command(command) {
                        self.end(id, Reason::Stopped).await;
                        let _ = done.send(());
                    }
                }
                Some(event) = events.recv() => self.event(event).await,
                () = tokio::time::sleep_until(wake) => {
                    let now = Instant::now();
                    self.overdue(now).await;
                    let idle = self.config.idle_exit;
                    if self.jobs.is_empty() && now.duration_since(self.active) >= idle && self.store.idle(now, idle) {
                        log::info!("idle; exiting");
                        return Ok(());
                    }
                }
            }
        }
    }
}

/// Runs `task` once the reply that names its id is on the way, so no signal of an id comes before the id.
fn after_reply(listener: ResponseDispatchListener, task: impl Future<Output = ()> + Send + 'static) {
    tokio::spawn(async move {
        listener.await;
        task.await;
    });
}

struct PictureText {
    conn: Connection,
    trusted: Vec<PathBuf>,
    shipped: PathBuf,
    store: Arc<Store<About, Changes>>,
    changes: Changes,
    commands: mpsc::UnboundedSender<Command>,
}

impl PictureText {
    /// The task that owns the pictures ends only with the service.
    fn tell(&self, command: Command) {
        let _ = self.commands.send(command);
    }

    /// The caller, when it may call.
    async fn caller(&self, header: &Header<'_>) -> Result<OwnedUniqueName, Error> {
        let name = caller::check(&self.conn, header, &self.trusted)
            .await
            .ok_or_else(|| Error::NotAllowed("only Andromeda's own programs may read pictures".into()))?;
        self.tell(Command::Called);
        Ok(name)
    }

    fn model(&self, name: &str) -> Result<&Model, Error> {
        self.store.model(name).ok_or_else(|| invalid(format!("no model {name:?}")))
    }

    fn state(&self, model: &Model) -> (&'static str, u64) {
        if !model.about.included {
            return self.store.state(model);
        }
        match models::state(&self.shipped, model) {
            Files::Ready => ("included", model.size()),
            Files::Absent | Files::Broken => ("broken", 0),
        }
    }

    /// The scripts whose models are here, and of those the ones `wanted` names, all of them without a name.
    async fn scripts(&self, wanted: &[String]) -> Result<(Vec<Script>, Vec<Script>), Error> {
        let known = |name: &String| name == Script::Latin.name() || Script::OTHERS.iter().any(|s| s.name() == name);
        if let Some(unknown) = wanted.iter().find(|name| !known(name)) {
            return Err(invalid(format!("no script {unknown:?}")));
        }
        let (mut ready, mut here) = (Vec::new(), Vec::new());
        for script in Script::OTHERS {
            let Some(model) = self.store.model(script.name()) else { continue };
            if self.store.state(model).0 != "ready" || !self.store.verify(model).await.map_err(failed)? {
                continue;
            }
            here.push(script);
            if wanted.is_empty() || wanted.iter().any(|name| name == script.name()) {
                ready.push(script);
            }
        }
        Ok((ready, here))
    }
}

#[zbus::interface(name = "org.andromeda.PictureText1")]
impl PictureText {
    #[allow(clippy::too_many_arguments)]
    #[zbus(out_args("id"))]
    async fn read(
        &self,
        pixels: OwnedFd,
        width: u32,
        height: u32,
        stride: u32,
        format: String,
        scripts: Vec<String>,
        #[zbus(header)] header: Header<'_>,
    ) -> Result<ResponseDispatchNotifier<u32>, Error> {
        let owner = self.caller(&header).await?;
        let pixels = Pixels::check(pixels.into(), width, height, stride, &format).map_err(|refused| match refused {
            Refused::TooLarge => Error::TooLarge(format!("over {} megapixels", LARGEST / 1_000_000)),
            Refused::Bad(why) => Error::BadPicture(why.into()),
        })?;
        let (ready, here) = self.scripts(&scripts).await?;
        let (reply, answer) = oneshot::channel();
        self.tell(Command::Reserve { owner: owner.clone(), pixels, ready, here, reply });
        let id = answer.await.map_err(failed)??;
        let (notifier, listener) = ResponseDispatchNotifier::new(id);
        let commands = self.commands.clone();
        after_reply(listener, async move {
            let _ = commands.send(Command::Start(id));
        });
        // A caller that left while its call ran is not seen to leave again.
        if let Ok(bus) = DBusProxy::new(&self.conn).await
            && matches!(bus.name_has_owner(BusName::Unique(owner.as_ref())).await, Ok(false))
        {
            self.tell(Command::Left(owner.as_str().to_owned()));
        }
        Ok(notifier)
    }

    async fn focus(
        &self,
        id: u32,
        x: i32,
        y: i32,
        width: u32,
        height: u32,
        #[zbus(header)] header: Header<'_>,
    ) -> Result<(), Error> {
        let owner = self.caller(&header).await?;
        let (left, top) = (x as f32, y as f32);
        self.tell(Command::Focus { id, owner, focus: [left, top, left + width as f32, top + height as f32] });
        Ok(())
    }

    async fn stop(&self, id: u32, #[zbus(header)] header: Header<'_>) -> Result<(), Error> {
        let owner = self.caller(&header).await?;
        let (done, ended) = oneshot::channel();
        self.tell(Command::Stop { id, owner, done });
        ended.await.map_err(failed)
    }

    #[zbus(out_args("models"))]
    async fn models(
        &self,
        #[zbus(header)] header: Header<'_>,
    ) -> Result<Vec<(String, String, String, String, String, u64, String, u64)>, Error> {
        self.caller(&header).await?;
        Ok(self
            .store
            .models()
            .iter()
            .map(|model| {
                let (state, loaded) = self.state(model);
                (
                    model.name.clone(),
                    model.about.scripts.clone(),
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
        let model = self.model(&name)?;
        if model.about.included {
            let (state, loaded) = self.state(model);
            self.changes.model_changed(&name, state, loaded, "").await;
        } else {
            self.store.download(model).await;
        }
        Ok(())
    }

    async fn remove(&self, name: String, #[zbus(header)] header: Header<'_>) -> Result<(), Error> {
        self.caller(&header).await?;
        let model = self.model(&name)?;
        if model.about.included {
            return Err(Error::Included(format!("{name} is part of the package")));
        }
        self.store.cancel(&name);
        self.store.delete(model).await.map_err(failed)
    }

    #[zbus(signal)]
    async fn found(to: &SignalEmitter<'_>, id: u32, lines: &[(u32, u32, Corners)]) -> zbus::Result<()>;

    #[zbus(signal)]
    async fn lines(to: &SignalEmitter<'_>, id: u32, lines: &[(u32, String, f64, Words)]) -> zbus::Result<()>;

    #[zbus(signal)]
    async fn ended(to: &SignalEmitter<'_>, id: u32, reason: &str, missing: &[&str]) -> zbus::Result<()>;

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
    let shipped = models::shipped_folder(FOLDER)?;
    let list = models::shipped(FOLDER)?;
    let data = models::data_dir(FOLDER)?;
    // It is there before the child's sandbox names it.
    tokio::fs::create_dir_all(&data).await?;
    let conn = Connection::session().await?;
    let store = Store::new(list, data, Changes(conn.clone()));
    let (commands, received) = mpsc::unbounded_channel();
    let (events, heard) = mpsc::unbounded_channel();
    let service = PictureText {
        conn: conn.clone(),
        trusted: config.trusted.clone(),
        shipped: shipped.clone(),
        store: store.clone(),
        changes: Changes(conn.clone()),
        commands,
    };
    conn.object_server().at(PATH, service).await?;
    let actor = Actor {
        conn,
        config,
        shipped,
        store,
        jobs: BTreeMap::new(),
        last_id: 0,
        touches: 0,
        engine: None,
        generation: 0,
        events,
        active: Instant::now(),
    };
    actor.run(received, heard, shutdown).await
}
