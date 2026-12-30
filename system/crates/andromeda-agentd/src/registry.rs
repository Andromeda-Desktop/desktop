use std::collections::{BTreeMap, HashMap, VecDeque};
use std::sync::{Arc, Mutex, MutexGuard, PoisonError};

use serde_json::{Map, Value, json};
use tokio::sync::{mpsc, oneshot, watch};

use crate::idl::ActionEntry;
use crate::look::{self, History};
use crate::proto::{Code, closest, err, failed, ok};

/// Registry, router table and state cache of all providers.
pub struct Shared {
    inner: Mutex<Inner>,
    changes: watch::Sender<u64>,
}

#[derive(Default)]
struct Inner {
    providers: BTreeMap<String, Provider>,
    windows: VecDeque<(u64, String, Arc<History>)>,
    next_link: u64,
    next_call: u64,
}

/// The action list stays after a disconnect, so calls to it answer `unavailable` instead of `not_found`.
struct Provider {
    actions: Vec<ActionEntry>,
    link: Link,
}

impl Provider {
    fn window_ids(&self) -> impl Iterator<Item = &str> {
        let windows = match &self.link {
            Link::Online(Online { cache: Cache::Synced { state, .. }, .. }) => state.get("windows"),
            _ => None,
        };
        windows.and_then(Value::as_array).into_iter().flatten().filter_map(|w| w.get("id")?.as_str())
    }
}

enum Link {
    Offline,
    Online(Online),
}

struct Online {
    id: u64,
    manifest_hash: String,
    tx: mpsc::UnboundedSender<String>,
    pending: HashMap<String, oneshot::Sender<Value>>,
    capture: Arc<tokio::sync::Mutex<()>>,
    cache: Cache,
    _close: oneshot::Sender<()>,
}

enum Cache {
    AwaitingSnapshot,
    Synced { seq: u64, state: Map<String, Value> },
}

/// One provider connection; a newer hello from the same provider makes it stale.
#[derive(Clone)]
pub struct LinkId {
    pub provider: String,
    id: u64,
}

pub enum Route {
    Provider(Call),
    Look(LinkId, Arc<tokio::sync::Mutex<()>>),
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
    pub fn new() -> Self {
        Self { inner: Mutex::default(), changes: watch::Sender::new(0) }
    }

    pub fn subscribe(&self) -> watch::Receiver<u64> {
        self.changes.subscribe()
    }

    fn lock(&self) -> MutexGuard<'_, Inner> {
        self.inner.lock().unwrap_or_else(PoisonError::into_inner)
    }

    fn changed(&self) {
        self.changes.send_modify(|n| *n += 1);
    }

    pub fn register(&self, hello: Hello, tx: mpsc::UnboundedSender<String>, close: oneshot::Sender<()>) -> LinkId {
        let mut inner = self.lock();
        inner.next_link += 1;
        let id = inner.next_link;
        let online = Online {
            id,
            manifest_hash: hello.manifest_hash,
            tx,
            pending: HashMap::new(),
            capture: Arc::default(),
            cache: Cache::AwaitingSnapshot,
            _close: close,
        };
        let new = Provider { actions: hello.actions, link: Link::Online(online) };
        if let Some(Provider { link: Link::Online(old), .. }) = inner.providers.insert(hello.provider.clone(), new) {
            inner.windows.retain(|(link, ..)| *link != old.id);
        }
        drop(inner);
        self.changed();
        LinkId { provider: hello.provider, id }
    }

    pub fn snapshot(&self, link: &LinkId, seq: u64, state: Map<String, Value>) {
        if let Some(online) = self.lock().online(link) {
            online.cache = Cache::Synced { seq, state };
        }
        self.changed();
    }

    /// Applies an event as a JSON merge patch (RFC 7386). Anything but the next seq takes the provider offline.
    pub fn event(&self, link: &LinkId, seq: u64, delta: &Value) -> Seq {
        let mut inner = self.lock();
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
        drop(inner);
        self.changed();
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
        set_offline(&mut self.lock(), link);
        self.changed();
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

    /// Answers from the cache only. Path segments name object keys, or entity ids inside a list.
    pub fn state(&self, path: &str) -> Value {
        let inner = self.lock();
        let mut synced = Vec::new();
        let mut unsynced = Vec::new();
        for (name, provider) in &inner.providers {
            match &provider.link {
                Link::Online(Online { cache: Cache::Synced { state, .. }, .. }) => synced.push(state),
                _ => unsynced.push(name.as_str()),
            }
        }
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
                Value::Array(list) => {
                    list.iter().find(|e| e.get("id").and_then(Value::as_str) == Some(segment)).ok_or_else(|| {
                        missing(path, segment, list.iter().filter_map(|e| e.get("id").and_then(Value::as_str)))
                    })
                }
                _ => Err(missing(path, segment, [])),
            };
            match next {
                Ok(n) => node = n,
                Err(e) => return e,
            }
        }
        ok(node.clone())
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
