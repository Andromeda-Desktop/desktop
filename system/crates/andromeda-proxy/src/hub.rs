//! The one owner of the list and of each proxy's state: every edit, network change and connection result goes
//! through here.

use std::collections::HashMap;
use std::collections::hash_map::RandomState;
use std::hash::{BuildHasher as _, Hasher as _};
use std::path::PathBuf;
use std::sync::{Arc, Mutex, MutexGuard, PoisonError};
use std::time::Duration;

use andromeda_rt::backoff::Backoff;
use rustls::pki_types::CertificateDer;
use tokio::sync::watch;
use tokio::time::Instant;

use crate::address::{self, Pasted};
use crate::dial::{Demand, Dialer, Failure, Login};
use crate::keyring::{Lookup, Secret, Secrets};
use crate::list::{self, Entry, Kind, Problem};
use crate::pac;
use crate::route::{self, Choice, HostPort};
use crate::state::{Event, Reason, State};

const SCRIPT_AGE: Duration = Duration::from_secs(3600);
/// How long a setup file that could not be read is left alone; one in use is tried again ever more rarely.
const SCRIPT_RETRY: Duration = Duration::from_secs(5);
const SCRIPT_RETRY_CAP: Duration = Duration::from_secs(600);
/// How long a proxy that could not be reached is tried after the others.
const UNREACHABLE: Duration = Duration::from_secs(60);
/// What `check` asks a proxy to reach: a name set aside for examples.
const PROBE: &str = "example.com";

pub struct Config {
    /// Holds `list.json`.
    pub dir: PathBuf,
    /// The binary run as `resolve`.
    pub helper: PathBuf,
    pub script_limit: Duration,
    pub roots: Vec<CertificateDer<'static>>,
    pub dialer: Dialer,
}

/// What a caller sets of a proxy; what it leaves out stays.
#[derive(Clone, Debug, Default)]
pub struct Fields {
    pub name: Option<String>,
    /// As pasted: it may carry a sign-in.
    pub address: Option<Secret>,
    pub kind: Option<Kind>,
    pub networks: Option<Vec<String>>,
    pub direct: Option<Vec<String>>,
    pub user: Option<String>,
    pub on: Option<bool>,
}

#[derive(Debug, PartialEq, Eq)]
pub enum Error {
    Unknown,
    Invalid(String),
    Storage(String),
    Keyring(String),
}

impl std::fmt::Display for Error {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        match self {
            Self::Unknown => f.write_str("there is no such proxy"),
            Self::Invalid(what) | Self::Keyring(what) => f.write_str(what),
            Self::Storage(what) => write!(f, "the list was not saved: {what}"),
        }
    }
}

impl std::error::Error for Error {}

/// Which proxy, as configured, a connection was planned with: a late result for an earlier one is ignored.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Ticket {
    id: String,
    generation: u64,
}

pub struct Plan {
    /// The name of the proxy in use; empty when none is involved.
    pub name: String,
    pub ticket: Option<Ticket>,
    /// Tried in order.
    pub choices: Vec<Choice>,
    login: Option<Arc<Login>>,
    signs_in: Vec<String>,
}

impl Plan {
    fn direct() -> Self {
        Self { name: String::new(), ticket: None, choices: vec![Choice::Direct], login: None, signs_in: Vec::new() }
    }

    /// The sign-in for `choice`: only a proxy the user gave it to gets one.
    pub fn login_for(&self, choice: &Choice) -> Option<&Login> {
        let key = choice.key()?;
        self.login.as_deref().filter(|_| self.signs_in.contains(&key))
    }
}

/// No route can be tried.
#[derive(Debug)]
pub struct Refusal {
    pub name: String,
    pub reason: Reason,
    pub detail: String,
}

/// What `check` found out about an address.
#[derive(Debug, PartialEq, Eq)]
pub struct Checked {
    pub kind: Kind,
    pub answers: bool,
    pub reason: Option<Reason>,
    pub wants_password: bool,
}

#[derive(Clone)]
enum LoginCache {
    Unread,
    Known(Option<Arc<Login>>),
}

enum Script {
    Unread,
    /// The last file that could be used; it answers until a newer one can.
    Read {
        resolver: Arc<pac::Resolver>,
        next: Reread,
    },
    /// None could be used yet: requests fail, and one that comes `SCRIPT_RETRY` after `since` starts another try.
    Unreadable {
        why: String,
        since: Instant,
    },
    /// That try runs.
    Retrying {
        why: String,
    },
}

impl Script {
    /// What a read leaves while none could be used before it.
    fn first(read: &Result<Arc<pac::Resolver>, String>) -> Self {
        match read {
            Ok(resolver) => Self::Read { resolver: resolver.clone(), next: Reread::after_a_read() },
            Err(why) => Self::Unreadable { why: why.clone(), since: Instant::now() },
        }
    }
}

/// When a setup file in use is read again, never while a request waits.
enum Reread {
    At(Instant, Backoff),
    Running,
}

impl Reread {
    fn after_a_read() -> Self {
        Self::At(Instant::now() + SCRIPT_AGE, Backoff::new(SCRIPT_RETRY, SCRIPT_RETRY_CAP))
    }
}

/// A proxy as it is shown.
#[derive(Debug)]
pub struct Listed {
    pub entry: Entry,
    pub state: State,
    /// A proxy its setup file named that wants the password and is not yet allowed it.
    pub asks: Option<String>,
}

struct Item {
    entry: Entry,
    state: State,
    generation: u64,
    login: LoginCache,
    script: Arc<tokio::sync::Mutex<Script>>,
    /// The first to ask stays until it is answered, so a `SetPassword` trusts the host the user saw.
    asks: Option<String>,
}

impl Item {
    fn new(entry: Entry, state: State, generation: u64) -> Self {
        let script = Arc::new(tokio::sync::Mutex::new(Script::Unread));
        Self { entry, state, generation, login: LoginCache::Unread, script, asks: None }
    }
}

/// The route of a proxy with a fixed address; none for the other kinds.
fn fixed(entry: &Entry) -> Option<Choice> {
    let at = || HostPort::parse(&entry.address);
    match entry.kind {
        Kind::Http => at().map(Choice::Http),
        Kind::Https => at().map(Choice::Https),
        Kind::Socks5 => at().map(Choice::Socks5),
        Kind::Setup | Kind::Direct => None,
    }
}

/// Whether the two send to the same place in the same way, so that who may get the password stands.
fn same_place(a: &Entry, b: &Entry) -> bool {
    let key = |entry: &Entry| fixed(entry).and_then(|route| route.key());
    a.kind == b.kind
        && match a.kind {
            Kind::Http | Kind::Https | Kind::Socks5 => key(a) == key(b),
            Kind::Setup => a.address == b.address,
            Kind::Direct => true,
        }
}

/// A fixed proxy's own address may get the password typed with it; a setup file's proxies are trusted one by one.
fn trust_own(entry: &mut Entry) {
    if let Some(own) = fixed(entry).and_then(|route| route.key()) {
        entry.signs_in = vec![own];
    }
}

struct Book {
    items: Vec<Item>,
    networks: Vec<String>,
    generations: u64,
    problem: Option<Problem>,
    /// When each proxy last could not be reached, by its `Choice::key`, on the networks of now.
    unreachable: HashMap<String, Instant>,
}

impl Book {
    fn is_unreachable(&self, choice: &Choice) -> bool {
        choice.key().and_then(|key| self.unreachable.get(&key)).is_some_and(|since| since.elapsed() < UNREACHABLE)
    }

    fn next_generation(&mut self) -> u64 {
        self.generations += 1;
        self.generations
    }

    fn entries(&self) -> Vec<Entry> {
        self.items.iter().map(|item| item.entry.clone()).collect()
    }

    fn view(&self) -> Vec<Listed> {
        let listed = |item: &Item| Listed { entry: item.entry.clone(), state: item.state, asks: item.asks.clone() };
        self.items.iter().map(listed).collect()
    }

    /// Brings every state in line with the switches and the network.
    fn settle(&mut self) {
        let chosen = route::in_use(&self.entries(), &self.networks);
        for (index, item) in self.items.iter_mut().enumerate() {
            let switch = if item.entry.on { Event::SwitchedOn } else { Event::SwitchedOff };
            let choice = if Some(index) == chosen { Event::Chosen } else { Event::NotChosen };
            item.state = item.state.after(switch).after(choice);
        }
    }
}

pub struct Hub {
    config: Config,
    secrets: Box<dyn Secrets>,
    book: Mutex<Book>,
    /// Held over an edit, so two never write the list from the same start.
    editing: tokio::sync::Mutex<()>,
    revision: watch::Sender<u64>,
}

fn new_id() -> String {
    format!("{:016x}", RandomState::new().build_hasher().finish())
}

/// `entry` with `fields` over it, and the password its address carried.
fn applied(entry: &Entry, fields: &Fields, new: bool) -> Result<(Entry, Option<Secret>), Error> {
    let invalid = |e: address::Error| Error::Invalid(e.to_string());
    let mut next = entry.clone();
    let mut password = None;
    if let Some(name) = &fields.name {
        next.name.clone_from(name);
    }
    if let Some(networks) = &fields.networks {
        next.networks.clone_from(networks);
    }
    if let Some(direct) = &fields.direct {
        next.direct.clone_from(direct);
    }
    if let Some(user) = &fields.user {
        next.user.clone_from(user);
    }
    if let Some(on) = fields.on {
        next.on = on;
    }
    let kind = fields.kind.unwrap_or(entry.kind);
    let given = fields.address.as_ref().map(Secret::reveal);
    if fields.kind == Some(Kind::Direct) || (given.is_none() && !new && kind == Kind::Direct) {
        if given.is_some_and(|a| !a.trim().is_empty()) {
            return Err(Error::Invalid("going direct has no address".into()));
        }
        next.kind = Kind::Direct;
        next.address.clear();
        next.user.clear();
        return Ok((next, None));
    }
    match given {
        Some(given) => {
            // A bare host:port keeps the kind the proxy had; one that says its kind wins over it.
            let keeps = !new && !given.contains("://") && !matches!(entry.kind, Kind::Direct | Kind::Setup);
            let Pasted { kind, address, user, password: carried } =
                address::parse(given, fields.kind.or(keeps.then_some(entry.kind))).map_err(invalid)?;
            next.kind = kind;
            next.address = address;
            if let Some(user) = user {
                next.user = user;
            }
            password = carried;
        }
        None if fields.kind.is_some() && !new => {
            let parsed = address::parse(&entry.address, Some(kind)).map_err(invalid)?;
            next.kind = parsed.kind;
            next.address = parsed.address;
        }
        None if new => return Err(Error::Invalid("a proxy needs an address".into())),
        None => {}
    }
    Ok((next, password))
}

impl Hub {
    pub fn new(config: Config, secrets: Box<dyn Secrets>, entries: Vec<Entry>, problem: Option<Problem>) -> Arc<Self> {
        let unreachable = HashMap::new();
        let mut book = Book { items: Vec::new(), networks: Vec::new(), generations: 0, problem, unreachable };
        for entry in entries {
            let generation = book.next_generation();
            book.items.push(Item::new(entry, State::Off, generation));
        }
        book.settle();
        Arc::new(Self {
            config,
            secrets,
            book: Mutex::new(book),
            editing: tokio::sync::Mutex::new(()),
            revision: watch::channel(0).0,
        })
    }

    fn book(&self) -> MutexGuard<'_, Book> {
        self.book.lock().unwrap_or_else(PoisonError::into_inner)
    }

    pub fn dialer(&self) -> &Dialer {
        &self.config.dialer
    }

    /// Changes whenever a proxy or its state does.
    pub fn subscribe(&self) -> watch::Receiver<u64> {
        self.revision.subscribe()
    }

    fn changed(&self) {
        self.revision.send_modify(|revision| *revision += 1);
    }

    pub fn proxies(&self) -> Vec<Listed> {
        self.book().view()
    }

    /// Why the list file was set aside, until a list is saved again.
    pub fn list_problem(&self) -> Option<Problem> {
        self.book().problem
    }

    pub fn is_empty(&self) -> bool {
        self.book().items.is_empty()
    }

    fn entry(&self, id: &str) -> Result<Entry, Error> {
        self.book().items.iter().find(|i| i.entry.id == id).map(|i| i.entry.clone()).ok_or(Error::Unknown)
    }

    /// Writes `entries`, then makes them the list; `touched` starts over even when its entry reads the same.
    async fn write(&self, entries: Vec<Entry>, touched: &str) -> Result<(), Error> {
        let (dir, stored) = (self.config.dir.clone(), entries.clone());
        tokio::task::spawn_blocking(move || list::save(&dir, &stored))
            .await
            .map_err(|e| Error::Storage(e.to_string()))?
            .map_err(|e| Error::Storage(e.to_string()))?;
        let mut book = self.book();
        let mut old = std::mem::take(&mut book.items);
        for entry in entries {
            let kept = old.iter().position(|item| item.entry.id == entry.id).map(|i| old.swap_remove(i));
            let item = match kept {
                Some(item) if item.entry == entry && entry.id != touched => item,
                Some(item) => {
                    let open = |asks: &String| !entry.signs_in.contains(asks) && same_place(&item.entry, &entry);
                    let asks = item.asks.clone().filter(open);
                    let state = item.state.after(Event::Changed);
                    // A setup file belongs to its link: no other edit has it read again.
                    let file = (entry.kind == Kind::Setup && same_place(&item.entry, &entry)).then_some(item.script);
                    let new = Item::new(entry, state, book.next_generation());
                    Item { asks, script: file.unwrap_or_else(|| new.script.clone()), ..new }
                }
                None => Item::new(entry, State::Off, book.next_generation()),
            };
            book.items.push(item);
        }
        book.problem = None;
        book.settle();
        drop(book);
        self.changed();
        Ok(())
    }

    async fn keep(&self, entry: &Entry, password: &Secret) -> Result<(), Error> {
        let label = format!("Andromeda proxy {}", entry.name);
        self.secrets.store(&entry.id, &label, password).await.map_err(Error::Keyring)
    }

    async fn forget(&self, id: &str) {
        if let Err(e) = self.secrets.erase(id).await {
            log::warn!("a password stayed behind: {e}");
        }
    }

    pub async fn add(&self, fields: Fields) -> Result<String, Error> {
        let _editing = self.editing.lock().await;
        let blank = Entry {
            id: new_id(),
            name: String::new(),
            address: String::new(),
            kind: Kind::Http,
            networks: Vec::new(),
            direct: Vec::new(),
            user: String::new(),
            on: true,
            signs_in: Vec::new(),
        };
        let (mut entry, password) = applied(&blank, &fields, true)?;
        if password.is_some() {
            trust_own(&mut entry);
        }
        list::check(&entry).map_err(Error::Invalid)?;
        if let Some(password) = &password {
            self.keep(&entry, password).await?;
        }
        let id = entry.id.clone();
        let mut entries = self.book().entries();
        entries.push(entry);
        if let Err(e) = self.write(entries, &id).await {
            if password.is_some() {
                self.forget(&id).await;
            }
            return Err(e);
        }
        Ok(id)
    }

    async fn replace(&self, entry: Entry) -> Result<(), Error> {
        let id = entry.id.clone();
        let mut entries = self.book().entries();
        for slot in entries.iter_mut().filter(|e| e.id == id) {
            slot.clone_from(&entry);
        }
        self.write(entries, &id).await
    }

    /// Another host, port, kind or setup link drops the password and who may get it.
    pub async fn change(&self, id: &str, fields: Fields) -> Result<(), Error> {
        let _editing = self.editing.lock().await;
        let old = self.entry(id)?;
        let (mut entry, password) = applied(&old, &fields, false)?;
        let moved = !same_place(&old, &entry);
        if moved {
            entry.signs_in.clear();
        }
        list::check(&entry).map_err(Error::Invalid)?;
        if moved {
            // Saved with nobody trusted before the keyring changes: a crash part way sends nothing anywhere new.
            self.replace(entry.clone()).await?;
            self.forget(id).await;
            if password.is_none() {
                return Ok(());
            }
        }
        if let Some(password) = &password {
            self.keep(&entry, password).await?;
            trust_own(&mut entry);
        }
        self.replace(entry).await
    }

    pub async fn remove(&self, id: &str) -> Result<(), Error> {
        let _editing = self.editing.lock().await;
        self.entry(id)?;
        let mut entries = self.book().entries();
        entries.retain(|e| e.id != id);
        self.write(entries, id).await?;
        self.forget(id).await;
        Ok(())
    }

    pub async fn switch(&self, id: &str, on: bool) -> Result<(), Error> {
        let _editing = self.editing.lock().await;
        let mut entry = self.entry(id)?;
        if entry.on == on {
            return Ok(());
        }
        entry.on = on;
        self.replace(entry).await
    }

    /// Gives the password to a fixed proxy's own address, or to the proxy of a setup file that asks for it. An empty
    /// one takes the stored one away. `host` is what the user was shown: the fixed address, or `asks`; empty with an
    /// empty password, and for a setup file while nothing asks. Nothing changes when it no longer matches.
    pub async fn set_password(&self, id: &str, user: &str, password: Secret, host: &str) -> Result<(), Error> {
        let _editing = self.editing.lock().await;
        let mut entry = self.entry(id)?;
        let asks = self.book().items.iter().find(|i| i.entry.id == id).and_then(|i| i.asks.clone());
        let receiver = match entry.kind {
            Kind::Direct => return Err(Error::Invalid("going direct has no sign-in".into())),
            _ if password.reveal().is_empty() => "",
            Kind::Http | Kind::Https | Kind::Socks5 => &entry.address,
            Kind::Setup => asks.as_deref().unwrap_or_default(),
        };
        if host != receiver {
            return Err(Error::Invalid(
                "the proxy that would get the password is not the one shown; look again and repeat".into(),
            ));
        }
        user.clone_into(&mut entry.user);
        list::check(&entry).map_err(Error::Invalid)?;
        if password.reveal().is_empty() {
            self.secrets.erase(id).await.map_err(Error::Keyring)?;
            entry.signs_in.clear();
        } else {
            self.keep(&entry, &password).await?;
            trust_own(&mut entry);
            if let Some(asked) = asks
                && entry.kind == Kind::Setup
                && !entry.signs_in.contains(&asked)
            {
                entry.signs_in.push(asked);
            }
        }
        self.replace(entry).await
    }

    /// The connections that are up now; empty without one.
    pub fn set_networks(&self, networks: Vec<String>) {
        let mut book = self.book();
        if book.networks == networks {
            return;
        }
        book.networks = networks;
        let mut generations = book.generations;
        for item in &mut book.items {
            generations += 1;
            item.generation = generations;
            item.state = item.state.after(Event::Changed);
            item.script = Arc::new(tokio::sync::Mutex::new(Script::Unread));
            item.asks = None;
        }
        book.generations = generations;
        book.unreachable.clear();
        book.settle();
        drop(book);
        self.changed();
    }

    /// `choices` with the proxies that could not be reached of late after the rest; otherwise in their order.
    pub fn in_turn(&self, choices: &[Choice]) -> Vec<Choice> {
        let book = self.book();
        let (dead, mut turns): (Vec<Choice>, Vec<Choice>) =
            choices.iter().cloned().partition(|choice| book.is_unreachable(choice));
        turns.extend(dead);
        turns
    }

    /// Whether a proxy that `choices` names before going direct could not be reached of late.
    pub fn passed_over(&self, choices: &[Choice]) -> bool {
        let book = self.book();
        choices.iter().take_while(|choice| **choice != Choice::Direct).any(|choice| book.is_unreachable(choice))
    }

    /// The proxy of `choice` could not be reached for a connection planned with `ticket`.
    pub fn unreachable(&self, ticket: &Ticket, choice: &Choice) {
        let mut book = self.book();
        // What an earlier network or setting found says nothing about this one.
        let current = book.items.iter().any(|i| i.entry.id == ticket.id && i.generation == ticket.generation);
        if current && let Some(key) = choice.key() {
            book.unreachable.insert(key, Instant::now());
        }
    }

    pub fn reachable(&self, choice: &Choice) {
        if let Some(key) = choice.key() {
            self.book().unreachable.remove(&key);
        }
    }

    /// A proxy of `ticket` wanted a sign-in. One a setup file named, not yet allowed the password, is asked about.
    pub fn refused(&self, ticket: &Ticket, choice: &Choice, demand: Demand) {
        let asked = {
            let mut book = self.book();
            let item = book.items.iter_mut().find(|i| i.entry.id == ticket.id && i.generation == ticket.generation);
            match (item, choice.key()) {
                (Some(item), Some(key))
                    if demand.takes_password
                        && item.entry.kind == Kind::Setup
                        && item.asks.is_none()
                        && !item.entry.signs_in.contains(&key) =>
                {
                    item.asks = Some(key);
                    true
                }
                _ => false,
            }
        };
        if asked {
            self.changed();
        }
        self.report(ticket, Err(demand.reason));
    }

    /// The result of a try with the proxy of `ticket`.
    pub fn report(&self, ticket: &Ticket, result: Result<(), Reason>) {
        let mut book = self.book();
        let Some(item) = book.items.iter_mut().find(|i| i.entry.id == ticket.id && i.generation == ticket.generation)
        else {
            return;
        };
        let event = match result {
            Ok(()) => Event::Succeeded,
            Err(reason) => Event::Failed(reason),
        };
        if matches!(result, Err(Reason::WrongPassword | Reason::NeedsPassword)) {
            item.login = LoginCache::Unread;
        }
        let next = item.state.after(event);
        if next == item.state {
            return;
        }
        if let State::Failing(reason) = next {
            log::warn!("{}: {}", item.entry.name, reason.name());
        }
        item.state = next;
        drop(book);
        self.changed();
    }

    /// The sign-in to send, read from the keyring once per proxy.
    async fn login(&self, entry: &Entry, ticket: &Ticket) -> Result<Option<Arc<Login>>, Reason> {
        let same = |i: &&mut Item| i.entry.id == ticket.id && i.generation == ticket.generation;
        if let Some(item) = self.book().items.iter_mut().find(same)
            && let LoginCache::Known(login) = &item.login
        {
            return Ok(login.clone());
        }
        let found = self.secrets.lookup(&entry.id).await;
        let login = match found {
            Ok(Lookup::Found(password)) => Some(Arc::new(Login { user: entry.user.clone(), password })),
            Ok(Lookup::Missing) => None,
            // Without a name there is no sign-in to wait for; asked again next time.
            Ok(Lookup::Unknown) if entry.user.is_empty() => return Ok(None),
            Ok(Lookup::Locked | Lookup::Unknown) => return Err(Reason::NeedsPassword),
            Err(e) => {
                log::warn!("{e}");
                return if entry.user.is_empty() { Ok(None) } else { Err(Reason::NeedsPassword) };
            }
        };
        match self.book().items.iter_mut().find(same) {
            Some(item) => {
                item.login = LoginCache::Known(login.clone());
                Ok(login)
            }
            // Changed while it was read: what the keyring holds now may be meant for another proxy.
            None => Ok(None),
        }
    }

    /// Fetches the file at `url` and loads it; `before` stands for a text that has not changed.
    async fn read_file(&self, url: &str, before: Option<Arc<pac::Resolver>>) -> Result<Arc<pac::Resolver>, String> {
        let (url, roots) = (url.to_owned(), self.config.roots.clone());
        let fetched = tokio::task::spawn_blocking(move || pac::fetch(&url, &roots)).await;
        let text = fetched.map_err(|e| e.to_string())??;
        if let Some(before) = before
            && before.text() == text
        {
            return Ok(before);
        }
        let resolver = pac::Resolver::new(self.config.helper.clone(), text);
        resolver.load(self.config.script_limit).await?;
        Ok(resolver)
    }

    /// Reads the file of `cache` again; one that cannot be used leaves the last.
    async fn reread(
        self: Arc<Self>,
        url: String,
        before: Arc<pac::Resolver>,
        cache: Arc<tokio::sync::Mutex<Script>>,
        mut backoff: Backoff,
    ) {
        let read = self.read_file(&url, Some(before)).await;
        match &mut *cache.lock().await {
            Script::Read { resolver, next } => match read {
                Ok(new) => {
                    *resolver = new;
                    *next = Reread::after_a_read();
                    self.file_read(&cache);
                }
                Err(why) => {
                    log::warn!("a setup file could not be read again, so the last one stays: {why}");
                    *next = Reread::At(Instant::now() + backoff.next_delay(), backoff);
                }
            },
            Script::Unread | Script::Unreadable { .. } | Script::Retrying { .. } => {}
        }
    }

    /// Another try at a file none of which could be used yet.
    async fn retry(self: Arc<Self>, url: String, cache: Arc<tokio::sync::Mutex<Script>>) {
        let read = self.read_file(&url, None).await;
        let mut slot = cache.lock().await;
        *slot = Script::first(&read);
        match read {
            Ok(_) => self.file_read(&cache),
            Err(why) => log::debug!("a setup file still cannot be used: {why}"),
        }
    }

    /// The file of `cache` could be used, which ends a failure to use it for the proxy that holds it now.
    fn file_read(&self, cache: &Arc<tokio::sync::Mutex<Script>>) {
        let mut book = self.book();
        let Some(item) = book.items.iter_mut().find(|i| Arc::ptr_eq(&i.script, cache)) else { return };
        let next = item.state.after(Event::FileRead);
        if next == item.state {
            return;
        }
        item.state = next;
        drop(book);
        self.changed();
    }

    /// What answers for the setup file at `url`. Only its first read holds a request up. A failure counts against the
    /// proxy of `ticket` while the cache is held, so that no later read is overtaken by it.
    async fn script(
        self: &Arc<Self>,
        url: &str,
        cache: &Arc<tokio::sync::Mutex<Script>>,
        ticket: Option<&Ticket>,
    ) -> Result<Arc<pac::Resolver>, String> {
        let mut slot = cache.lock().await;
        let why = match &mut *slot {
            Script::Read { resolver, next } => {
                if matches!(next, Reread::At(at, _) if *at <= Instant::now())
                    && let Reread::At(_, backoff) = std::mem::replace(next, Reread::Running)
                {
                    tokio::spawn(self.clone().reread(url.to_owned(), resolver.clone(), cache.clone(), backoff));
                }
                return Ok(resolver.clone());
            }
            Script::Unreadable { why, since } if since.elapsed() >= SCRIPT_RETRY => {
                let why = why.clone();
                *slot = Script::Retrying { why: why.clone() };
                tokio::spawn(self.clone().retry(url.to_owned(), cache.clone()));
                why
            }
            Script::Unreadable { why, .. } | Script::Retrying { why } => why.clone(),
            Script::Unread => {
                let read = self.read_file(url, None).await;
                *slot = Script::first(&read);
                match read {
                    Ok(resolver) => return Ok(resolver),
                    Err(why) => why,
                }
            }
        };
        if let Some(ticket) = ticket {
            self.report(ticket, Err(Reason::SetupFile));
        }
        Err(why)
    }

    async fn ask(&self, resolver: &pac::Resolver, url: &str, host: &str) -> Result<Vec<Choice>, String> {
        let answer = resolver.answer(url, host, self.config.script_limit).await?;
        route::parse_answer(&answer).ok_or_else(|| "the setup file names no route the relay knows".into())
    }

    /// The routes for a connection to `host`; `url` is what a setup file is asked about.
    pub async fn plan(self: &Arc<Self>, host: &str, url: &str) -> Result<Plan, Refusal> {
        if route::is_loopback(host) {
            return Ok(Plan::direct());
        }
        let found = {
            let book = self.book();
            let used = |i: &&Item| matches!(i.state, State::InUse | State::Failing(_));
            book.items.iter().find(used).map(|item| {
                let ticket = Ticket { id: item.entry.id.clone(), generation: item.generation };
                (item.entry.clone(), ticket, item.script.clone())
            })
        };
        let Some((entry, ticket, script)) = found else { return Ok(Plan::direct()) };
        if route::goes_direct(host, &entry.direct) {
            return Ok(Plan::direct());
        }
        let refuse = |reason: Reason, detail: String| {
            self.report(&ticket, Err(reason));
            Refusal { name: entry.name.clone(), reason, detail }
        };
        let choices = match entry.kind {
            Kind::Direct => vec![Choice::Direct],
            Kind::Http | Kind::Https | Kind::Socks5 => {
                vec![fixed(&entry).ok_or_else(|| refuse(Reason::NoAnswer, "its address is not valid".into()))?]
            }
            Kind::Setup => {
                let read = self.script(&entry.address, &script, Some(&ticket)).await;
                let resolver = read.map_err(|detail| {
                    let name = entry.name.clone();
                    Refusal { name, reason: Reason::SetupFile, detail }
                })?;
                let choices = self.ask(&resolver, url, host).await.map_err(|e| refuse(Reason::SetupFile, e))?;
                // Whatever it answers, going direct too.
                self.file_read(&script);
                choices
            }
        };
        // The keyring is read, and may be locked, only for a proxy that may get what it holds.
        let trusted = choices.iter().filter_map(Choice::key).any(|key| entry.signs_in.contains(&key));
        let login = if trusted {
            self.login(&entry, &ticket).await.map_err(|reason| refuse(reason, String::new()))?
        } else {
            None
        };
        Ok(Plan { name: entry.name, ticket: Some(ticket), choices, login, signs_in: entry.signs_in })
    }

    /// Reads which kind `address` is and tries it, past the list and the relay.
    pub async fn check(self: &Arc<Self>, address: &Secret) -> Result<Checked, Error> {
        let pasted = address::parse(address.reveal(), None).map_err(|e| Error::Invalid(e.to_string()))?;
        let login = pasted.password.map(|password| Login { user: pasted.user.clone().unwrap_or_default(), password });
        let kind = pasted.kind;
        let proxy = |at: Option<HostPort>, make: fn(HostPort) -> Choice| {
            at.map(make).ok_or_else(|| Error::Invalid("the address is not valid".into()))
        };
        let route = match kind {
            Kind::Http => proxy(HostPort::parse(&pasted.address), Choice::Http)?,
            Kind::Https => proxy(HostPort::parse(&pasted.address), Choice::Https)?,
            Kind::Socks5 => proxy(HostPort::parse(&pasted.address), Choice::Socks5)?,
            Kind::Direct => Choice::Direct,
            Kind::Setup => {
                let cache = Arc::new(tokio::sync::Mutex::new(Script::Unread));
                let choices = match self.script(&pasted.address, &cache, None).await {
                    Ok(resolver) => self.ask(&resolver, &format!("http://{PROBE}/"), PROBE).await,
                    Err(e) => Err(e),
                };
                match choices {
                    Ok(choices) => choices.into_iter().find(|c| *c != Choice::Direct).unwrap_or(Choice::Direct),
                    Err(e) => {
                        log::info!("checking a setup file: {e}");
                        let reason = Some(Reason::SetupFile);
                        return Ok(Checked { kind, answers: false, reason, wants_password: false });
                    }
                }
            }
        };
        if route == Choice::Direct {
            return Ok(Checked { kind, answers: true, reason: None, wants_password: false });
        }
        let target = HostPort { host: PROBE.into(), port: 443 };
        let (answers, reason, wants_password) = match self.config.dialer.tunnel(&route, &target, login.as_ref()).await {
            Ok(_) | Err(Failure::Refused(..) | Failure::Target(_)) => (true, None, false),
            Err(Failure::SignIn(Demand { reason: Reason::NeedsPassword, .. })) => (true, None, true),
            Err(Failure::SignIn(Demand { reason, .. })) => (true, Some(reason), reason == Reason::WrongPassword),
            Err(Failure::Unreachable(e) | Failure::NoReply(e)) => {
                log::info!("checking a proxy: {e}");
                (false, Some(Reason::NoAnswer), false)
            }
        };
        Ok(Checked { kind, answers, reason, wants_password })
    }
}
