use std::collections::{BTreeMap, BTreeSet};
use std::mem::discriminant;
use std::path::{Path, PathBuf};
use std::sync::{Arc, Mutex, MutexGuard, PoisonError};
use std::time::{Duration, Instant};

use andromeda_rt::{backoff::Backoff, ipc::check_peer};
use serde_json::{Value, json};
use tokio::io::AsyncWriteExt;
use tokio::net::UnixStream;
use tokio::sync::{oneshot, watch};

use crate::access::{Access, Event, Scope};
use crate::desktop::{self, Desktop};
use crate::proto::{Code, err, ok};
use crate::reach::Reach;
use crate::registry::Shared;

/// How long after a look or an input an agent counts as at work in that window.
const WORKS_FOR: Duration = Duration::from_secs(10);

#[derive(Default)]
pub struct Agents {
    inner: Mutex<Inner>,
    changes: watch::Sender<()>,
    /// Apart from `changes`, whose receivers are the shells that watch.
    marks: watch::Sender<()>,
    sessions: watch::Sender<()>,
    watching: watch::Sender<bool>,
    /// Programs that may answer for the user besides the installed shell: test builds.
    shells: Vec<PathBuf>,
}

#[derive(Default)]
struct Inner {
    next: u64,
    agents: BTreeMap<String, Agent>,
    remembered: BTreeSet<PathBuf>,
}

struct Agent {
    pid: i32,
    name: String,
    program: PathBuf,
    cwd: String,
    reason: String,
    access: Access,
    since: Option<Instant>,
    app: Option<String>,
    last: Option<String>,
    acted: Option<Instant>,
    waiting: Option<oneshot::Sender<Value>>,
    desktop: Option<Desktop>,
    changes: watch::Sender<()>,
}

fn clean(text: &str, limit: usize) -> String {
    text.chars().filter(|c| !c.is_control()).take(limit).collect()
}

fn parent(pid: i32) -> (PathBuf, String) {
    let status = std::fs::read_to_string(format!("/proc/{pid}/status")).unwrap_or_default();
    let Some(parent) = status.lines().find_map(|s| s.strip_prefix("PPid:")).and_then(|s| s.trim().parse::<u32>().ok())
    else {
        return (PathBuf::new(), String::new());
    };
    let link = |name| std::fs::read_link(format!("/proc/{parent}/{name}")).unwrap_or_default();
    (link("exe"), link("cwd").to_string_lossy().into_owned())
}

fn state_file() -> std::io::Result<PathBuf> {
    std::env::var_os("XDG_STATE_HOME")
        .map(PathBuf::from)
        .filter(|p| p.is_absolute())
        .or_else(|| std::env::home_dir().map(|home| home.join(".local/state")))
        .map(|base| base.join("andromeda/agents.json"))
        .ok_or_else(|| std::io::Error::other("no state directory"))
}

fn save(programs: &BTreeSet<PathBuf>) -> std::io::Result<()> {
    let path = state_file()?;
    let dir = path.parent().ok_or_else(|| std::io::Error::other("no parent directory"))?;
    std::fs::create_dir_all(dir)?;
    let file = tempfile::NamedTempFile::new_in(dir)?;
    serde_json::to_writer(&file, programs)?;
    file.persist(path)?;
    Ok(())
}

async fn wake(path: &Path) -> std::io::Result<()> {
    let mut stream = UnixStream::connect(path).await?;
    check_peer(&stream)?;
    stream.write_all(b"agents-watch").await?;
    stream.shutdown().await
}

pub async fn wake_shell(shared: &Shared) {
    let mut watching = shared.agents.watching.subscribe();
    let mut retry = Backoff::new(Duration::from_secs(1), Duration::from_secs(30));
    loop {
        let connected = *watching.borrow_and_update();
        if connected || shared.agents.lock().agents.is_empty() {
            retry.reset();
            if watching.changed().await.is_err() {
                return;
            }
            continue;
        }
        tokio::select! {
            _ = watching.changed() => retry.reset(),
            () = async {
                if let Some(path) = shared.compositor_socket("andromeda-shell-")
                    && let Err(e) = wake(&path).await {
                    log::debug!("wake shell: {e}");
                }
                tokio::time::sleep(retry.next_delay()).await;
            } => {}
        }
    }
}

fn scope_name(scope: &Scope) -> &'static str {
    match scope {
        Scope::All => "all",
        Scope::Windows(_) => "windows",
        Scope::Separate => "separate",
    }
}

fn denied() -> Value {
    err(Code::PermissionDenied, "invalid agent for this process", "", "")
}

fn conflict() -> Value {
    err(Code::Conflict, "this event does not apply", "", "")
}

fn cancelled() -> Value {
    err(Code::Cancelled, "desktop access was cancelled", "", "")
}

impl Agent {
    fn view(&self, id: &str) -> Value {
        let (state, scope) = match &self.access {
            Access::None => ("none", None),
            Access::Asking => ("asking", None),
            Access::Starting => ("starting", None),
            Access::Refused => ("refused", None),
            Access::Running(s) => ("running", Some(s)),
            Access::Paused(s) => ("paused", Some(s)),
        };
        let program = self.program.file_name().unwrap_or_default().to_string_lossy();
        let mut view = json!({"id":id,"name":self.name,"program":program,"cwd":self.cwd,"state":state,
            "reason":self.reason,"since_ms":self.since.map_or(0, |t| t.elapsed().as_millis())});
        if let Some(scope) = scope {
            view["scope"] = scope_name(scope).into();
        }
        if let Some(Scope::Windows(ids)) = scope {
            view["windows"] = json!(ids);
        }
        if let Some(app) = &self.app {
            view["app"] = json!(app);
        }
        if let Some(desktop) = &self.desktop {
            view["display"] = json!(desktop.display);
        }
        view
    }

    fn scope(&self) -> Result<&Scope, Value> {
        match &self.access {
            Access::None => Err(err(
                Code::PermissionDenied,
                "desktop access is required",
                "call use_desktop with a reason first",
                "",
            )),
            Access::Asking | Access::Starting => {
                Err(err(Code::Unavailable, "asking the user for desktop access", "", ""))
            }
            Access::Paused(_) => Err(err(Code::Unavailable, "desktop access is paused", "", "")),
            Access::Refused => {
                Err(err(Code::PermissionDenied, "desktop access refused", "the user said no; do not ask again", ""))
            }
            Access::Running(scope) => Ok(scope),
        }
    }

    fn reply(&self) -> Value {
        match self.scope() {
            Ok(scope) => ok(json!({"scope":scope_name(scope)})),
            Err(e) => e,
        }
    }

    fn transition(&mut self, event: Event) -> bool {
        let Some(next) = self.access.after(event) else { return false };
        // A window that joins or leaves the grant must not cancel the call that opened or closed it.
        let same = discriminant(&self.access) == discriminant(&next);
        self.access = next;
        if !same {
            self.changes.send_replace(());
        }
        match self.access {
            Access::None => {
                self.since = None;
                self.desktop = None;
                self.app = None;
                self.last = None;
                self.acted = None;
                self.reason.clear();
            }
            Access::Running(_) => {
                self.since.get_or_insert_with(Instant::now);
            }
            Access::Asking | Access::Starting | Access::Paused(_) | Access::Refused => {}
        }
        if !matches!(self.access, Access::Asking | Access::Starting)
            && let Some(waiter) = self.waiting.take()
        {
            let _ = waiter.send(if self.access == Access::None { cancelled() } else { self.reply() });
        }
        true
    }
}

/// Takes an agent out of the user's window each time its access to them pauses or ends.
async fn let_go(shared: Arc<Shared>, id: String, mut changes: watch::Receiver<()>) {
    loop {
        let gone = changes.changed().await.is_err();
        let access = if gone { Access::None } else { shared.agents.state(&id) };
        if matches!(access, Access::Running(_)) {
            continue;
        }
        shared.release(&id).await;
        if !matches!(access, Access::Paused(_)) {
            return;
        }
    }
}

pub struct Registration<'a> {
    pub id: String,
    agents: &'a Agents,
}

impl Drop for Registration<'_> {
    fn drop(&mut self) {
        self.agents.lock().agents.remove(&self.id);
        self.agents.notify();
        if self.agents.changes.receiver_count() == 0 {
            self.agents.watching.send_replace(false);
        }
    }
}

pub struct Watcher<'a> {
    agents: &'a Agents,
    changes: watch::Receiver<()>,
    registry: watch::Receiver<u64>,
    windows: Option<Value>,
}

impl Watcher<'_> {
    pub fn snapshot(&mut self, shared: &Shared) -> Value {
        self.registry.borrow_and_update();
        let inner = self.agents.lock();
        let asking = inner.agents.values().any(|a| a.access == Access::Asking);
        let mut ordered: Vec<_> = inner.agents.iter().collect();
        ordered.sort_by_key(|(id, _)| id.len());
        let agents: Vec<_> = ordered.into_iter().map(|(id, a)| a.view(id)).collect();
        drop(inner);
        let mut list = json!({"agents":agents});
        self.windows = asking.then(|| shared.picker());
        if let Some(windows) = &self.windows {
            list["windows"] = windows.clone();
        }
        list
    }

    pub async fn next(&mut self, shared: &Shared) -> Value {
        loop {
            tokio::select! {
                biased;
                _ = self.changes.changed() => break,
                _ = self.registry.changed(), if self.windows.is_some() => {
                    if self.windows.as_ref() != Some(&shared.picker()) { break }
                }
            }
        }
        self.snapshot(shared)
    }
}

impl Drop for Watcher<'_> {
    fn drop(&mut self) {
        let mut inner = self.agents.lock();
        if self.agents.changes.receiver_count() == 1 {
            for agent in inner.agents.values_mut() {
                if agent.access == Access::Asking {
                    agent.transition(Event::Dismiss);
                }
            }
            self.agents.watching.send_replace(false);
        }
    }
}

struct Question<'a> {
    agents: &'a Agents,
    id: &'a str,
    reply: oneshot::Receiver<Value>,
}

impl Drop for Question<'_> {
    fn drop(&mut self) {
        self.reply.close();
        if let Some(agent) = self.agents.lock().agents.get_mut(self.id)
            && agent.waiting.as_ref().is_some_and(oneshot::Sender::is_closed)
            && agent.transition(Event::Dismiss)
        {
            self.agents.changes.send_replace(());
        }
    }
}

pub struct Grant {
    pub registry: Arc<Shared>,
    pub reach: Reach,
    pub display: Option<String>,
    pub changes: watch::Receiver<()>,
}

impl Agents {
    pub fn new(shells: Vec<PathBuf>) -> Self {
        Self { shells, ..Self::default() }
    }

    /// Whether `pid` answers for the user.
    pub fn is_shell(&self, pid: i32) -> bool {
        std::fs::read_link(format!("/proc/{pid}/exe"))
            .is_ok_and(|exe| exe == Path::new("/usr/bin/andromeda-shell") || self.shells.contains(&exe))
    }

    pub fn load(&self) {
        let result = state_file().and_then(std::fs::read).and_then(|data| Ok(serde_json::from_slice(&data)?));
        self.lock().remembered = result.unwrap_or_else(|e| {
            if e.kind() == std::io::ErrorKind::NotFound {
                log::debug!("reading agents.json: {e}");
            } else {
                log::warn!("reading agents.json: {e}");
            }
            BTreeSet::new()
        });
    }

    fn lock(&self) -> MutexGuard<'_, Inner> {
        self.inner.lock().unwrap_or_else(PoisonError::into_inner)
    }

    pub fn register(&self, pid: i32, name: &str) -> Registration<'_> {
        let (program, cwd) = parent(pid);
        let mut inner = self.lock();
        inner.next += 1;
        let id = format!("g{}", inner.next);
        inner.agents.insert(
            id.clone(),
            Agent {
                name: clean(name, 64),
                pid,
                program,
                cwd,
                reason: String::new(),
                access: Access::None,
                since: None,
                app: None,
                last: None,
                acted: None,
                waiting: None,
                desktop: None,
                changes: watch::Sender::new(()),
            },
        );
        self.changes.send_replace(());
        if self.changes.receiver_count() == 0 {
            self.watching.send_replace(false);
        }
        Registration { id, agents: self }
    }

    pub fn watch(&self, shared: &Shared) -> Watcher<'_> {
        let changes = self.changes.subscribe();
        self.watching.send_replace(true);
        Watcher { agents: self, changes, registry: shared.subscribe(), windows: None }
    }

    pub async fn access(shared: &Arc<Shared>, pid: i32, id: &str, reason: &str) -> Value {
        let agents = &shared.agents;
        let mut watching = agents.watching.subscribe();
        let (mut question, need_shell) = {
            let mut inner = agents.lock();
            let Inner { agents: entries, remembered, .. } = &mut *inner;
            let Some(agent) = entries.get_mut(id).filter(|a| a.pid == pid) else { return denied() };
            if !agent.transition(Event::Ask) {
                return agent.reply();
            }
            agent.reason = clean(reason, 300);
            let (tx, reply) = oneshot::channel();
            agent.waiting = Some(tx);
            let automatic = agent.program.is_absolute() && remembered.contains(&agent.program);
            if automatic && agent.transition(Event::Allow(Scope::Separate)) {
                Self::start(shared, id, agent);
            }
            agents.changes.send_replace(());
            let need_shell = agents.changes.receiver_count() == 0;
            if need_shell {
                agents.watching.send_replace(false);
            }
            (Question { agents, id, reply }, need_shell && !automatic)
        };
        if need_shell {
            tokio::select! {
                result = &mut question.reply => return result.unwrap_or_else(|_| cancelled()),
                result = tokio::time::timeout(Duration::from_secs(5), watching.wait_for(|ready| *ready)) => {
                    if result.is_err() {
                        return err(Code::Unavailable, "no shell is watching for access requests", "", "");
                    }
                }
            }
        }
        (&mut question.reply).await.unwrap_or_else(|_| cancelled())
    }

    fn start(shared: &Arc<Shared>, id: &str, agent: &Agent) {
        tokio::spawn(desktop::run(
            Arc::clone(shared),
            id.to_owned(),
            agent.changes.subscribe(),
            shared.agents.sessions.subscribe(),
        ));
    }

    pub fn view_target(shared: &Arc<Shared>, id: &str) -> Option<(Arc<Shared>, Option<String>)> {
        let (registry, last, reach) = {
            let inner = shared.agents.lock();
            let agent = inner.agents.get(id)?;
            let scope = match &agent.access {
                Access::Running(scope) | Access::Paused(scope) => scope,
                Access::None | Access::Asking | Access::Starting | Access::Refused => return None,
            };
            let registry = match scope {
                Scope::Separate => Arc::clone(&agent.desktop.as_ref()?.registry),
                Scope::Windows(_) | Scope::All => Arc::clone(shared),
            };
            (registry, agent.last.clone(), Reach::of(scope))
        };
        let target = registry.picture_window(last.as_deref(), &reach);
        Some((registry, target))
    }

    pub fn grant(shared: &Arc<Shared>, pid: i32, id: &str) -> Result<Grant, Value> {
        let inner = shared.agents.lock();
        let agent = inner.agents.get(id).filter(|a| a.pid == pid).ok_or_else(denied)?;
        let scope = agent.scope()?;
        let (registry, display) = match scope {
            Scope::Windows(_) | Scope::All => (Arc::clone(shared), None),
            Scope::Separate => {
                let desktop = agent.desktop.as_ref().ok_or_else(cancelled)?;
                (Arc::clone(&desktop.registry), Some(desktop.display.clone()))
            }
        };
        Ok(Grant { registry, reach: Reach::of(scope), display, changes: agent.changes.subscribe() })
    }

    pub fn acted(&self, id: &str, grant: &Grant, window: &str) {
        let app = grant.registry.app(window);
        if let Some(agent) = self.lock().agents.get_mut(id)
            && !grant.changes.has_changed().unwrap_or(true)
        {
            agent.acted = Some(Instant::now());
            if agent.last.as_deref() != Some(window) || agent.app != app {
                agent.last = Some(window.to_owned());
                agent.app = app;
                self.changes.send_replace(());
            }
            self.marks.send_replace(());
        }
    }

    /// Changes whenever `marks` may.
    pub fn shared_windows(&self) -> watch::Receiver<()> {
        self.marks.subscribe()
    }

    /// The agents at work in the user's windows, as `window.marks` takes them, and when the first of them counts as
    /// quiet.
    pub fn marks(&self, shared: &Shared) -> (Value, Option<Instant>) {
        let now = Instant::now();
        let mut quiet: Option<Instant> = None;
        let mut agents = Vec::new();
        {
            let inner = self.lock();
            for (id, agent) in &inner.agents {
                let Access::Running(scope @ (Scope::Windows(_) | Scope::All)) = &agent.access else { continue };
                let until = agent.acted.map(|t| t + WORKS_FOR).filter(|t| *t > now);
                quiet = quiet.into_iter().chain(until).min();
                agents.push((id.clone(), agent.name.clone(), Reach::of(scope), until.and(agent.last.clone())));
            }
        }
        let agents = agents
            .into_iter()
            .map(|(id, name, reach, at)| json!({"agent":id,"name":name,"windows":shared.windows_in(&reach),"at":at}))
            .collect();
        (agents, quiet)
    }

    /// An agent came, went, or got another access.
    fn notify(&self) {
        self.changes.send_replace(());
        self.marks.send_replace(());
    }

    pub fn answer(shared: &Arc<Shared>, request: &Value) -> Value {
        let id = request["agent"].as_str().unwrap_or_default();
        let event = match request["event"].as_str() {
            Some("allow") => Event::Allow(match request["scope"].as_str() {
                Some("separate") => Scope::Separate,
                Some("all") => Scope::All,
                Some("windows") => {
                    let Ok(ids) = serde_json::from_value::<BTreeSet<String>>(request["windows"].clone()) else {
                        return conflict();
                    };
                    if ids.contains("") {
                        return conflict();
                    }
                    Scope::Windows(ids)
                }
                _ => return conflict(),
            }),
            Some("refuse") => Event::Refuse,
            Some("dismiss") => Event::Dismiss,
            Some("pause") => Event::Pause,
            Some("resume") => Event::Resume,
            Some("stop") => Event::Stop,
            _ => return conflict(),
        };
        let agents = &shared.agents;
        let mut inner = agents.lock();
        let Inner { agents: entries, remembered, .. } = &mut *inner;
        let Some(agent) = entries.get_mut(id) else { return conflict() };
        let forget = matches!(event, Event::Stop | Event::Refuse);
        let resumed = event == Event::Resume;
        let allowed = matches!(event, Event::Allow(_));
        if !agent.transition(event) {
            return conflict();
        }
        if resumed && let Some(desktop) = &agent.desktop {
            desktop.registry.forget_looks();
            desktop.thaw();
        } else if resumed {
            shared.forget_looks();
        }
        let mut dirty = false;
        if agent.access == Access::Starting {
            if request["remember"] == true && agent.program.is_absolute() {
                dirty = remembered.insert(agent.program.clone());
            }
            Self::start(shared, id, agent);
        } else if allowed {
            tokio::spawn(let_go(Arc::clone(shared), id.to_owned(), agent.changes.subscribe()));
        } else if forget {
            dirty = remembered.remove(&agent.program);
        }
        agents.notify();
        if dirty && let Err(e) = save(remembered) {
            if !forget {
                remembered.remove(&agent.program);
            }
            log::warn!("saving agents.json: {e}");
            return err(Code::Unavailable, "could not save the desktop preference", "", "");
        }
        ok(Value::Null)
    }

    pub async fn drained(&self) {
        self.sessions.closed().await;
    }

    pub fn started(&self, id: &str, changes: &watch::Receiver<()>, result: Result<Desktop, String>) {
        let mut inner = self.lock();
        let Some(agent) = inner.agents.get_mut(id) else { return };
        if changes.has_changed().unwrap_or(true) {
            return;
        }
        match result {
            Ok(desktop) => {
                agent.desktop = Some(desktop);
                agent.transition(Event::Started);
            }
            Err(reason) => {
                if let Some(waiter) = agent.waiting.take() {
                    let _ = waiter.send(err(Code::Unavailable, &reason, "", ""));
                }
                agent.transition(Event::Dismiss);
            }
        }
        self.changes.send_replace(());
    }

    pub fn ended(&self, id: &str, registry: &Arc<Shared>) {
        if let Some(agent) = self.lock().agents.get_mut(id)
            && agent.desktop.as_ref().is_some_and(|d| Arc::ptr_eq(&d.registry, registry))
            && agent.transition(Event::Stop)
        {
            self.changes.send_replace(());
        }
    }

    fn all(&self, event: &Event) {
        let mut inner = self.lock();
        let mut changed = false;
        for agent in inner.agents.values_mut() {
            changed |= agent.transition(event.clone());
        }
        if changed {
            self.notify();
        }
    }

    pub fn pause_all(&self) {
        self.all(&Event::Pause);
    }

    pub fn window_closed(&self, id: &str) {
        self.all(&Event::WindowClosed(id.to_owned()));
    }

    pub fn dialog(&self, window: &str, of: &str) {
        self.all(&Event::Dialog { window: window.to_owned(), of: of.to_owned() });
    }

    fn state(&self, id: &str) -> Access {
        self.lock().agents.get(id).map_or(Access::None, |agent| agent.access.clone())
    }
}
