use std::collections::{BTreeMap, BTreeSet, HashMap, VecDeque};
use std::path::{Path, PathBuf};
use std::sync::{Arc, Mutex, MutexGuard, PoisonError};

use serde_json::{Map, Value, json};
use tokio::sync::{Semaphore, mpsc, oneshot, watch};

use crate::agents::Agents;
use crate::idl::ActionEntry;
use crate::look::{self, History};
use crate::proto::{Code, closest, err, failed, ok};
use crate::reach::{Reach, keeps_passwords};
use crate::{client, input};

/// Registry, router table and state cache of all providers.
pub struct Shared {
    pub agents: Agents,
    inner: Mutex<Inner>,
    changes: watch::Sender<u64>,
}

#[derive(Default)]
struct Inner {
    providers: BTreeMap<String, Provider>,
    windows: VecDeque<(u64, String, Arc<History>)>,
    /// Per window, the revision of its first look since the start or the last pause.
    looked: HashMap<String, i64>,
    next_link: u64,
    next_call: u64,
}

/// The action list stays after a disconnect, so calls to it answer `unavailable` instead of `not_found`.
struct Provider {
    actions: Vec<ActionEntry>,
    link: Link,
}

impl Provider {
    fn windows(&self) -> &[Value] {
        match &self.link {
            Link::Online(Online { cache: Cache::Synced { state, .. }, .. }) => {
                state.get("windows").and_then(Value::as_array).map(Vec::as_slice).unwrap_or_default()
            }
            _ => &[],
        }
    }

    fn window_ids(&self) -> impl Iterator<Item = &str> {
        self.windows().iter().filter_map(|w| w.get("id")?.as_str())
    }
}

enum Link {
    Offline,
    Online(Online),
}

struct Online {
    path: PathBuf,
    id: u64,
    manifest_hash: String,
    tx: mpsc::UnboundedSender<String>,
    pending: HashMap<String, oneshot::Sender<Value>>,
    capture: Arc<Semaphore>,
    cache: Cache,
    _close: oneshot::Sender<()>,
}

enum Cache {
    AwaitingSnapshot,
    Synced { seq: u64, state: Map<String, Value> },
}

/// One provider connection; a newer hello from the same provider makes it stale.
#[derive(Clone, PartialEq, Eq)]
pub struct LinkId {
    pub provider: String,
    id: u64,
}

pub enum Route {
    Provider(Call),
    Look(LinkId, Arc<Semaphore>),
}

pub struct Call {
    id: String,
    pub link: LinkId,
    pub reply: oneshot::Receiver<Value>,
}

pub enum Seq {
    InOrder,
    Gap,
}

pub struct Hello {
    pub provider: String,
    pub manifest_hash: String,
    pub actions: Vec<ActionEntry>,
}

impl Inner {
    fn windows(&self) -> BTreeSet<String> {
        self.providers.values().flat_map(Provider::window_ids).map(str::to_owned).collect()
    }

    fn online(&mut self, link: &LinkId) -> Option<&mut Online> {
        match self.providers.get_mut(&link.provider).map(|p| &mut p.link) {
            Some(Link::Online(online)) if online.id == link.id => Some(online),
            _ => None,
        }
    }

    fn actions(&self) -> impl Iterator<Item = (&String, &Provider, &ActionEntry, bool)> {
        let builtin = !self.providers.values().any(|p| p.actions.iter().any(|a| a.name == look::NAME));
        self.providers.iter().flat_map(move |(name, p)| {
            let offers = |action| p.actions.iter().any(|a| a.name == action);
            let look = builtin && matches!(p.link, Link::Online(_)) && offers(look::CHANGES) && offers(look::CAPTURE);
            p.actions
                .iter()
                .filter(|a| !a.internal)
                .map(move |a| (name, p, a, false))
                .chain(look.then(|| (name, p, &*look::ENTRY, true)))
        })
    }
}

impl Shared {
    pub fn new(agents: Agents) -> Self {
        Self { agents, inner: Mutex::default(), changes: watch::Sender::new(0) }
    }

    pub fn subscribe(&self) -> watch::Receiver<u64> {
        self.changes.subscribe()
    }

    fn lock(&self) -> MutexGuard<'_, Inner> {
        self.inner.lock().unwrap_or_else(PoisonError::into_inner)
    }

    fn changed(&self, inner: &Inner, before: &BTreeSet<String>) {
        if !before.is_empty() {
            for id in before.difference(&inner.windows()) {
                self.agents.window_closed(id);
            }
        }
        for window in inner.providers.values().flat_map(Provider::windows) {
            if let (Some(id), Some(of)) = (window["id"].as_str(), window["parent"].as_str()) {
                self.agents.dialog(id, of);
            }
        }
        self.changes.send_modify(|n| *n += 1);
    }

    pub fn compositor_socket(&self, prefix: &str) -> Option<PathBuf> {
        let inner = self.lock();
        let Link::Online(online) = &inner.providers.get("compositor")?.link else { return None };
        let socket = online.path.file_name()?.to_str()?.strip_prefix("andromeda-provider-")?;
        Some(online.path.with_file_name(format!("{prefix}{socket}")))
    }

    pub fn picker(&self) -> Value {
        self.lock().providers.values().flat_map(Provider::windows).filter(|w| !keeps_passwords(w)).filter_map(|w| {
            let id = w["id"].as_str()?;
            Some(json!({"id":id,"app_id":w["app_id"].as_str().unwrap_or_default(),"title":w["title"].as_str().unwrap_or_default()}))
        }).collect()
    }

    /// The open windows that `reach` covers.
    pub fn windows_in(&self, reach: &Reach) -> Vec<String> {
        let inner = self.lock();
        let windows = inner.providers.values().flat_map(Provider::windows).filter(|w| reach.sees(w));
        windows.filter_map(|w| w["id"].as_str().map(str::to_owned)).collect()
    }

    /// Whether `reach` covers `id`; a window nobody knows is left to the router to miss.
    pub fn reachable(&self, reach: &Reach, id: &str) -> bool {
        let inner = self.lock();
        let window = inner.providers.values().flat_map(Provider::windows).find(|w| w["id"] == id);
        window.map_or(!matches!(reach, Reach::Picked(_)), |w| reach.sees(w))
    }

    pub fn picture_window(&self, last: Option<&str>, reach: &Reach) -> Option<String> {
        let inner = self.lock();
        let mut focused = None;
        for w in inner.providers.values().flat_map(Provider::windows) {
            let Some(id) = w["id"].as_str() else { continue };
            if !reach.sees(w) {
                continue;
            }
            if Some(id) == last {
                return Some(id.to_owned());
            }
            if w["focused"] == true {
                focused = Some(id.to_owned());
            }
        }
        focused
    }

    /// The app and the title of a window.
    pub fn names(&self, id: &str) -> (Option<String>, Option<String>) {
        let inner = self.lock();
        let Some(window) = inner.providers.values().flat_map(Provider::windows).find(|w| w["id"] == id) else {
            return (None, None);
        };
        let name = |key: &str| window[key].as_str().map(str::to_owned);
        (name("app_id"), name("title"))
    }

    pub fn register(
        &self,
        hello: Hello,
        path: &Path,
        tx: mpsc::UnboundedSender<String>,
        close: oneshot::Sender<()>,
    ) -> LinkId {
        let mut inner = self.lock();
        let before = inner.windows();
        inner.next_link += 1;
        let id = inner.next_link;
        let online = Online {
            path: path.to_owned(),
            id,
            manifest_hash: hello.manifest_hash,
            tx,
            pending: HashMap::new(),
            capture: Arc::new(Semaphore::new(1)),
            cache: Cache::AwaitingSnapshot,
            _close: close,
        };
        let new = Provider { actions: hello.actions, link: Link::Online(online) };
        if let Some(Provider { link: Link::Online(old), .. }) = inner.providers.insert(hello.provider.clone(), new) {
            inner.windows.retain(|(link, ..)| *link != old.id);
        }
        self.changed(&inner, &before);
        LinkId { provider: hello.provider, id }
    }

    pub fn snapshot(&self, link: &LinkId, seq: u64, state: Map<String, Value>) {
        let mut inner = self.lock();
        let before = inner.windows();
        if let Some(online) = inner.online(link) {
            online.cache = Cache::Synced { seq, state };
        }
        self.changed(&inner, &before);
    }

    /// Applies an event as a JSON merge patch (RFC 7386). Anything but the next seq takes the provider offline.
    pub fn event(&self, link: &LinkId, seq: u64, delta: &Value) -> Seq {
        let mut inner = self.lock();
        let before = inner.windows();
        let Some(online) = inner.online(link) else { return Seq::InOrder };
        let applied = match (&mut online.cache, delta) {
            (Cache::Synced { seq: last, state }, Value::Object(patch)) if seq == *last + 1 => {
                *last = seq;
                merge_object(state, patch);
                true
            }
            _ => false,
        };
        if !applied {
            set_offline(&mut inner, link);
        }
        self.changed(&inner, &before);
        if applied { Seq::InOrder } else { Seq::Gap }
    }

    pub fn complete(&self, link: &LinkId, result: Value) {
        let mut inner = self.lock();
        let Some(online) = inner.online(link) else { return };
        let Some(waiter) = result.get("id").and_then(Value::as_str).and_then(|id| online.pending.remove(id)) else {
            log::debug!("{}: result for no pending call", link.provider);
            return;
        };
        let _ = waiter.send(result);
    }

    pub fn offline(&self, link: &LinkId) {
        let mut inner = self.lock();
        let before = inner.windows();
        set_offline(&mut inner, link);
        self.changed(&inner, &before);
    }

    pub fn preview(&self, id: &str) -> Option<(LinkId, Arc<Semaphore>)> {
        let inner = self.lock();
        inner.providers.iter().find_map(|(name, p)| {
            let Link::Online(online) = &p.link else { return None };
            if !p.window_ids().any(|w| w == id)
                || ![look::CHANGES, look::CAPTURE].iter().all(|action| p.actions.iter().any(|a| a.name == *action))
            {
                return None;
            }
            Some((LinkId { provider: name.clone(), id: online.id }, Arc::clone(&online.capture)))
        })
    }

    pub fn route(&self, action: &str, args: &Map<String, Value>) -> Result<Route, Value> {
        let inner = self.lock();
        let owner = inner.actions().filter(|(_, _, entry, _)| entry.name == action).min_by_key(|(_, p, _, builtin)| {
            !*builtin || !args.get("id").and_then(Value::as_str).is_some_and(|id| p.window_ids().any(|w| w == id))
        });
        let Some((name, provider, entry, builtin)) = owner else {
            let near = closest(action, inner.actions().map(|(_, _, a, _)| a.name.as_str()));
            let example =
                near.first().map_or_else(|| "andromeda help --json".to_owned(), |a| format!("andromeda act {a}"));
            return Err(err(
                Code::NotFound,
                &format!("no action named {action}"),
                &format!("closest: {}", near.join(", ")),
                &example,
            ));
        };
        entry.check_args(args).map_err(failed)?;
        let Link::Online(online) = &provider.link else {
            return Err(err(
                Code::Unavailable,
                &format!("provider {name} is not connected"),
                &format!("{action} works again when {name} restarts and connects"),
                &format!("andromeda act {action}"),
            ));
        };
        let link = LinkId { provider: name.clone(), id: online.id };
        if builtin {
            return Ok(Route::Look(link, Arc::clone(&online.capture)));
        }
        drop(inner);
        self.call(&link, action, args).map(Route::Provider)
    }

    pub fn call(&self, link: &LinkId, action: &str, args: &Map<String, Value>) -> Result<Call, Value> {
        let mut inner = self.lock();
        inner.next_call += 1;
        let id = format!("a{}", inner.next_call);
        let online = inner.online(link).ok_or_else(|| err(Code::Unavailable, "provider disconnected", "retry", ""))?;
        let message = json!({ "op": "call", "id": id, "action": action, "args": args, "actor": "cli" });
        let (waiter, reply) = oneshot::channel();
        online
            .tx
            .send(format!("{message}\n"))
            .map_err(|_| err(Code::Unavailable, "provider disconnected", "retry", ""))?;
        online.pending.insert(id.clone(), waiter);
        Ok(Call { id, link: link.clone(), reply })
    }

    /// The connected provider that has `action`.
    pub fn offering(&self, action: &str) -> Option<LinkId> {
        self.lock().providers.iter().find_map(|(name, p)| {
            let Link::Online(online) = &p.link else { return None };
            let offers = p.actions.iter().any(|a| a.name == action);
            offers.then(|| LinkId { provider: name.clone(), id: online.id })
        })
    }

    /// The agent's input leaves the user's windows.
    pub async fn release(&self, agent: &str) {
        let Some(link) = self.offering(input::RELEASE) else { return };
        let args = Map::from_iter([("agent".to_owned(), Value::from(agent))]);
        if let Ok(call) = self.call(&link, input::RELEASE, &args) {
            let reply = client::invoke(self, input::RELEASE, call).await;
            if reply["ok"] != true {
                log::warn!("releasing the windows of {agent}: {}", reply["error"]["message"]);
            }
        }
    }

    pub fn cancel(&self, call: &Call) {
        if let Some(online) = self.lock().online(&call.link) {
            online.pending.remove(&call.id);
        }
    }

    pub fn window_hint(&self, link: &LinkId, id: &str) -> Option<String> {
        let inner = self.lock();
        let provider = inner.providers.get(&link.provider)?;
        if !matches!(&provider.link, Link::Online(o) if o.id == link.id) {
            return None;
        }
        let near = closest(id, provider.window_ids().filter(|w| *w != id));
        (!near.is_empty()).then(|| format!("closest: {}", near.join(", ")))
    }

    pub fn history(&self, link: &LinkId, id: &str, quiet: Option<&look::Changes>) -> Option<Arc<History>> {
        let mut inner = self.lock();
        let index = inner.windows.iter().position(|(owner, key, _)| *owner == link.id && key == id)?;
        let mut entry = inner.windows.remove(index)?;
        if let Some(changes) = quiet {
            Arc::make_mut(&mut entry.2).quiet(changes);
        }
        let history = Arc::clone(&entry.2);
        inner.windows.push_front(entry);
        Some(history)
    }

    pub fn remember(&self, link: &LinkId, id: &str, history: History) {
        let mut inner = self.lock();
        if inner.online(link).is_none() {
            return;
        }
        if let Some(index) = inner.windows.iter().position(|(owner, key, _)| *owner == link.id && key == id) {
            if inner.windows[index].2.rev > history.rev {
                return;
            }
            inner.windows.remove(index);
        }
        inner.windows.push_front((link.id, id.to_owned(), Arc::new(history)));
        inner.windows.truncate(16);
    }

    pub fn looked(&self, id: &str, rev: i64) {
        let mut inner = self.lock();
        if !inner.looked.contains_key(id) {
            let open = inner.windows();
            inner.looked.retain(|window, _| open.contains(window));
            inner.looked.insert(id.to_owned(), rev);
        }
    }

    /// Places from before a pause are not trusted, even when nothing seems to have changed.
    pub fn looked_since_pause(&self, id: &str, rev: i64) -> bool {
        self.lock().looked.get(id).is_some_and(|first| rev >= *first)
    }

    pub fn forget_looks(&self) {
        self.lock().looked.clear();
    }

    /// Answers from the cache only. Path segments name object keys, or entity ids inside a list.
    pub fn state(&self, path: &str, reach: Option<&Reach>) -> Value {
        let inner = self.lock();
        let mut covered = Map::new();
        if let Some(reach @ (Reach::Picked(_) | Reach::All)) = reach {
            let windows: Vec<_> =
                inner.providers.values().flat_map(Provider::windows).filter(|w| reach.sees(w)).collect();
            covered.insert("windows".into(), json!(windows));
            if matches!(reach, Reach::Picked(_)) {
                return select_state(path, &[&covered], &[]);
            }
        }
        let mut synced = Vec::new();
        let mut unsynced = Vec::new();
        // The first map that has a key answers for it.
        if !covered.is_empty() {
            synced.push(&covered);
        }
        for (name, provider) in &inner.providers {
            match &provider.link {
                Link::Online(Online { cache: Cache::Synced { state, .. }, .. }) => synced.push(state),
                _ => unsynced.push(name.as_str()),
            }
        }
        select_state(path, &synced, &unsynced)
    }

    pub fn help(&self) -> Value {
        let inner = self.lock();
        let mut providers = Vec::new();
        let mut actions = Vec::new();
        for (name, provider) in &inner.providers {
            let (online, hash) = match &provider.link {
                Link::Online(o) => (true, Value::from(o.manifest_hash.as_str())),
                Link::Offline => (false, Value::Null),
            };
            providers.push(json!({ "name": name, "online": online, "manifest_hash": hash }));
        }
        for (name, provider, action, _) in inner.actions() {
            let online = matches!(provider.link, Link::Online(_));
            let mut entry = action.raw.clone();
            if let Value::Object(fields) = &mut entry {
                fields.insert("provider".into(), name.as_str().into());
                fields.insert("available".into(), online.into());
            }
            actions.push(entry);
        }
        ok(json!({ "providers": providers, "actions": actions }))
    }
}

fn select_state(path: &str, synced: &[&Map<String, Value>], unsynced: &[&str]) -> Value {
    let mut segments = path.split('.').filter(|s| !s.is_empty());
    let Some(first) = segments.next() else {
        let mut all = Map::new();
        for state in synced.iter().rev() {
            all.extend(state.iter().map(|(k, v)| (k.clone(), v.clone())));
        }
        return ok(Value::Object(all));
    };
    let Some(mut node) = synced.iter().find_map(|s| s.get(first)) else {
        if !unsynced.is_empty() {
            return err(
                Code::Unavailable,
                &format!("no state for {first} while {} is not connected", unsynced.join(", ")),
                "the state comes back when the provider connects and sends a snapshot",
                &format!("andromeda state {path}"),
            );
        }
        return missing(path, first, synced.iter().flat_map(|s| s.keys().map(String::as_str)));
    };
    for segment in segments {
        let next = match node {
            Value::Object(map) => {
                map.get(segment).ok_or_else(|| missing(path, segment, map.keys().map(String::as_str)))
            }
            Value::Array(list) => list
                .iter()
                .find(|e| e.get("id").and_then(Value::as_str) == Some(segment))
                .ok_or_else(|| missing(path, segment, list.iter().filter_map(|e| e.get("id").and_then(Value::as_str)))),
            _ => Err(missing(path, segment, [])),
        };
        match next {
            Ok(n) => node = n,
            Err(e) => return e,
        }
    }
    ok(node.clone())
}

fn set_offline(inner: &mut Inner, link: &LinkId) {
    if inner.online(link).is_some()
        && let Some(provider) = inner.providers.get_mut(&link.provider)
    {
        provider.link = Link::Offline;
        inner.windows.retain(|(owner, ..)| *owner != link.id);
    }
}

fn missing<'a>(path: &str, segment: &str, candidates: impl IntoIterator<Item = &'a str>) -> Value {
    err(
        Code::NotFound,
        &format!("{path}: nothing named {segment}"),
        &format!("closest: {}", closest(segment, candidates).join(", ")),
        "andromeda state",
    )
}

fn merge_object(target: &mut Map<String, Value>, patch: &Map<String, Value>) {
    for (key, value) in patch {
        match (target.get_mut(key), value) {
            (_, Value::Null) => {
                target.remove(key);
            }
            (Some(Value::Object(inner)), Value::Object(sub)) => merge_object(inner, sub),
            (_, Value::Object(sub)) => {
                let mut fresh = Map::new();
                merge_object(&mut fresh, sub);
                target.insert(key.clone(), Value::Object(fresh));
            }
            _ => {
                target.insert(key.clone(), value.clone());
            }
        }
    }
}
