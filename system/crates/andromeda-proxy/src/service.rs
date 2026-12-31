//! `org.andromeda.Proxy1` (`system/data/org.andromeda.Proxy1.xml`), and when the session is told the address.

use std::collections::HashMap;
use std::io;
use std::path::PathBuf;
use std::sync::{Arc, Mutex, MutexGuard, PoisonError};
use std::time::{Duration, Instant};

use andromeda_rt::logged::Logged as _;
use andromeda_rt::{file, proxy};
use zbus::object_server::InterfaceRef;
use zbus::{OwnedVariant, Variant, fdo, interface};

use crate::hub::{Error, Fields, Hub, Listed};
use crate::keyring::Secret;
use crate::list::{Kind, Problem};
use crate::publish::{Foreign, Publisher, url};

pub const NAME: &str = "org.andromeda.Proxy1";
pub const PATH: &str = "/org/andromeda/Proxy1";

/// Whether this session was told of the relay. It is never taken back while the session runs: open apps keep it.
#[derive(Clone, Debug)]
enum Told {
    No { foreign: Foreign },
    Yes { foreign: Foreign },
    Ended,
}

pub struct Publication {
    publisher: Publisher,
    hub: Arc<Hub>,
    port: u16,
    /// Those that are the relay's in the environment: the port now, those this session had and the last one before.
    ports: Vec<u16>,
    /// Those this session had, the newest last: the `ports` file, which tells the readers of the address the same.
    session: Vec<u16>,
    /// `$XDG_RUNTIME_DIR/andromeda-proxy`.
    runtime: PathBuf,
    told: Mutex<Told>,
    /// Held over a change of `told` and what it does to the session.
    turn: tokio::sync::Mutex<()>,
}

async fn write(dir: PathBuf, name: &'static str, content: String) -> io::Result<()> {
    tokio::task::spawn_blocking(move || file::replace(&dir, name, content.as_bytes(), 0o644))
        .await
        .map_err(io::Error::other)?
}

impl Publication {
    /// `previous`: the port of the relay before this one, in whatever session. `had`: the `ports` file.
    pub fn new(
        publisher: Publisher,
        hub: Arc<Hub>,
        port: u16,
        previous: Option<u16>,
        had: Vec<u16>,
        runtime: PathBuf,
    ) -> Arc<Self> {
        let mut session = had;
        session.retain(|&p| p != port);
        session.push(port);
        session.drain(..session.len().saturating_sub(proxy::PORTS_KEPT));
        let mut ports = session.clone();
        ports.extend(previous.filter(|p| !session.contains(p)));
        let told = Mutex::new(Told::No { foreign: Foreign::default() });
        Arc::new(Self { publisher, hub, port, ports, session, runtime, told, turn: tokio::sync::Mutex::new(()) })
    }

    fn told(&self) -> Told {
        self.told.lock().unwrap_or_else(PoisonError::into_inner).clone()
    }

    fn set(&self, told: Told) {
        *self.told.lock().unwrap_or_else(PoisonError::into_inner) = told;
    }

    /// Empty while the list is empty and none was added since the session began.
    pub fn address(&self) -> String {
        match self.told() {
            Told::Yes { .. } => url(self.port),
            Told::No { .. } | Told::Ended => String::new(),
        }
    }

    pub fn foreign(&self) -> Foreign {
        match self.told() {
            Told::No { foreign } | Told::Yes { foreign } => foreign,
            Told::Ended => Foreign::default(),
        }
    }

    async fn tell(&self) {
        write(self.runtime.clone(), "published", String::new()).await.logged("the runtime folder");
        let had = proxy::ports_file(&self.session);
        write(self.runtime.clone(), proxy::PORTS, had).await.logged("the list of ports");
        let foreign = self.publisher.publish(self.port, &self.ports).await;
        self.keep_address(&foreign).await;
        self.set(Told::Yes { foreign });
    }

    /// The address file is there only while the environment leaves apps to the relay: its readers cannot see the
    /// session's environment.
    async fn keep_address(&self, foreign: &Foreign) {
        if foreign.environment.is_some() {
            self.forget_address().await;
        } else {
            let content = format!("{}\n", url(self.port));
            write(self.runtime.clone(), "address", content).await.logged("the address file");
        }
    }

    async fn forget_address(&self) {
        match tokio::fs::remove_file(self.runtime.join("address")).await {
            Err(e) if e.kind() != io::ErrorKind::NotFound => log::warn!("the address file: {e}"),
            Ok(()) | Err(_) => {}
        }
    }

    /// At start: name the relay when the list asks for it or this session knows it already, else take back what an
    /// earlier session left.
    pub async fn start(&self) {
        let _turn = self.turn.lock().await;
        let before = tokio::fs::try_exists(self.runtime.join("published")).await.logged("the runtime folder");
        if !self.hub.is_empty() || before == Some(true) {
            self.tell().await;
        } else {
            self.publisher.withdraw(&self.ports).await;
            self.forget_address().await;
            self.set(Told::No { foreign: self.publisher.foreign(&self.ports).await });
        }
    }

    /// After a change of the list.
    pub async fn sync(&self) {
        let _turn = self.turn.lock().await;
        match self.told() {
            Told::No { .. } if !self.hub.is_empty() => self.tell().await,
            Told::No { .. } => self.set(Told::No { foreign: self.publisher.foreign(&self.ports).await }),
            Told::Yes { foreign: before } => {
                let foreign = self.publisher.foreign(&self.ports).await;
                if foreign.environment.is_some() != before.environment.is_some() {
                    self.keep_address(&foreign).await;
                }
                self.set(Told::Yes { foreign });
            }
            Told::Ended => {}
        }
    }

    /// The session ends: nothing may go on naming a relay that is gone.
    pub async fn end(&self) {
        let _turn = self.turn.lock().await;
        if let Told::Yes { .. } = self.told() {
            self.publisher.withdraw(&self.ports).await;
            self.forget_address().await;
        }
        self.set(Told::Ended);
    }
}

struct Activity {
    running: usize,
    /// When a method call last ended, or the service started.
    last: Instant,
}

/// The method calls of the service, so that it never exits under one.
#[derive(Clone)]
pub struct Calls(Arc<Mutex<Activity>>);

impl Calls {
    fn activity(&self) -> MutexGuard<'_, Activity> {
        self.0.lock().unwrap_or_else(PoisonError::into_inner)
    }

    fn start(&self) -> Call {
        self.activity().running += 1;
        Call(self.clone())
    }

    /// Whether no call runs and none ended within `limit`.
    pub fn quiet(&self, limit: Duration) -> bool {
        let activity = self.activity();
        activity.running == 0 && activity.last.elapsed() >= limit
    }
}

/// One running call, until dropped.
struct Call(Calls);

impl Drop for Call {
    fn drop(&mut self) {
        let mut activity = self.0.activity();
        activity.running -= 1;
        activity.last = Instant::now();
    }
}

pub struct Service {
    hub: Arc<Hub>,
    publication: Arc<Publication>,
    calls: Calls,
}

fn bus_error(error: &Error) -> fdo::Error {
    match error {
        Error::Unknown | Error::Invalid(_) => fdo::Error::InvalidArgs(error.to_string()),
        Error::Storage(_) | Error::Keyring(_) => fdo::Error::Failed(error.to_string()),
    }
}

fn fields(entry: HashMap<String, OwnedVariant>) -> fdo::Result<Fields> {
    let mut fields = Fields::default();
    for (key, value) in entry {
        let wrong = |_| fdo::Error::InvalidArgs(format!("{key} has the wrong type"));
        match key.as_str() {
            "name" => fields.name = Some(String::try_from(value).map_err(wrong)?),
            "address" => fields.address = Some(Secret::new(String::try_from(value).map_err(wrong)?)),
            "kind" => {
                let name = String::try_from(value).map_err(wrong)?;
                let kind = Kind::from_name(&name).ok_or_else(|| fdo::Error::InvalidArgs("no such kind".into()))?;
                fields.kind = Some(kind);
            }
            "networks" => fields.networks = Some(Vec::try_from(value).map_err(wrong)?),
            "direct" => fields.direct = Some(Vec::try_from(value).map_err(wrong)?),
            "user" => fields.user = Some(String::try_from(value).map_err(wrong)?),
            "on" => fields.on = Some(bool::try_from(value).map_err(wrong)?),
            _ => return Err(fdo::Error::InvalidArgs(format!("no key {key}"))),
        }
    }
    Ok(fields)
}

fn dictionary<const N: usize>(pairs: [(&str, Variant<'_>); N]) -> HashMap<String, OwnedVariant> {
    pairs
        .into_iter()
        .filter_map(|(key, value)| Some((key.to_owned(), value.try_to_owned().logged("a D-Bus value")?)))
        .collect()
}

fn described(Listed { entry, state, asks }: Listed) -> HashMap<String, OwnedVariant> {
    dictionary([
        ("asks", asks.unwrap_or_default().into()),
        ("id", entry.id.into()),
        ("name", entry.name.into()),
        ("address", entry.address.into()),
        ("kind", entry.kind.name().into()),
        ("networks", entry.networks.into()),
        ("direct", entry.direct.into()),
        ("user", entry.user.into()),
        ("on", entry.on.into()),
        ("state", state.name().into()),
        ("reason", state.reason().into()),
    ])
}

impl Service {
    pub fn new(hub: Arc<Hub>, publication: Arc<Publication>) -> Self {
        let calls = Calls(Arc::new(Mutex::new(Activity { running: 0, last: Instant::now() })));
        Self { hub, publication, calls }
    }

    pub fn calls(&self) -> Calls {
        self.calls.clone()
    }
}

#[interface(name = "org.andromeda.Proxy1")]
impl Service {
    async fn add(&self, entry: HashMap<String, OwnedVariant>) -> fdo::Result<String> {
        let _call = self.calls.start();
        let id = self.hub.add(fields(entry)?).await.map_err(|e| bus_error(&e))?;
        self.publication.sync().await;
        Ok(id)
    }

    async fn change(&self, id: &str, entry: HashMap<String, OwnedVariant>) -> fdo::Result<()> {
        let _call = self.calls.start();
        self.hub.change(id, fields(entry)?).await.map_err(|e| bus_error(&e))?;
        self.publication.sync().await;
        Ok(())
    }

    async fn remove(&self, id: &str) -> fdo::Result<()> {
        let _call = self.calls.start();
        self.hub.remove(id).await.map_err(|e| bus_error(&e))?;
        self.publication.sync().await;
        Ok(())
    }

    async fn switch(&self, id: &str, on: bool) -> fdo::Result<()> {
        let _call = self.calls.start();
        self.hub.switch(id, on).await.map_err(|e| bus_error(&e))
    }

    async fn set_password(&self, id: &str, user: &str, password: String, host: &str) -> fdo::Result<()> {
        let _call = self.calls.start();
        self.hub.set_password(id, user, Secret::new(password), host).await.map_err(|e| bus_error(&e))
    }

    async fn check(&self, address: String) -> fdo::Result<HashMap<String, OwnedVariant>> {
        let _call = self.calls.start();
        let checked = self.hub.check(&Secret::new(address)).await.map_err(|e| bus_error(&e))?;
        Ok(dictionary([
            ("kind", checked.kind.name().into()),
            ("answers", checked.answers.into()),
            ("reason", checked.reason.map_or("", |r| r.name()).into()),
            ("wants-password", checked.wants_password.into()),
        ]))
    }

    #[zbus(property)]
    fn proxies(&self) -> Vec<HashMap<String, OwnedVariant>> {
        self.hub.proxies().into_iter().map(described).collect()
    }

    #[zbus(property)]
    fn list_problem(&self) -> String {
        self.hub.list_problem().map_or("", Problem::name).to_owned()
    }

    #[zbus(property)]
    fn address(&self) -> String {
        self.publication.address()
    }

    #[zbus(property)]
    fn foreign_proxy(&self) -> String {
        self.publication.foreign().environment.unwrap_or_default()
    }

    #[zbus(property)]
    fn foreign_gnome_proxy(&self) -> String {
        self.publication.foreign().gnome.unwrap_or_default()
    }
}

/// Signals what changed, and names the relay when a change calls for it.
pub async fn announce(service: InterfaceRef<Service>, hub: Arc<Hub>, publication: Arc<Publication>) {
    let mut revisions = hub.subscribe();
    let (mut address, mut foreign) = (publication.address(), publication.foreign());
    let mut problem = hub.list_problem();
    while revisions.changed().await.is_ok() {
        publication.sync().await;
        let emitter = service.signal_emitter();
        let interface = service.get().await;
        interface.proxies_changed(emitter).await.logged("PropertiesChanged");
        if hub.list_problem() != problem {
            problem = hub.list_problem();
            interface.list_problem_changed(emitter).await.logged("PropertiesChanged");
        }
        if publication.address() != address {
            address = publication.address();
            interface.address_changed(emitter).await.logged("PropertiesChanged");
        }
        let now = publication.foreign();
        if now.environment != foreign.environment {
            interface.foreign_proxy_changed(emitter).await.logged("PropertiesChanged");
        }
        if now.gnome != foreign.gnome {
            interface.foreign_gnome_proxy_changed(emitter).await.logged("PropertiesChanged");
        }
        foreign = now;
        // Many connections can report at once; one signal tells them all.
        tokio::time::sleep(Duration::from_millis(100)).await;
    }
}
