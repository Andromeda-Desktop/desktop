//! `org.andromeda.Store1` on the session bus at `/org/andromeda/Store1`: Flathub's catalogue, the apps on this
//! computer, and one line of installs and removals that every window shows. Closing a window stops nothing.

mod android;
mod from_file;

use std::collections::{HashMap, HashSet};
use std::path::{Path, PathBuf};
use std::pin::Pin;
use std::sync::atomic::{AtomicBool, AtomicUsize, Ordering};
use std::sync::{Arc, Mutex, MutexGuard, PoisonError};
use std::time::{Duration, Instant, SystemTime, UNIX_EPOCH};

use anyhow::Context;
use futures_util::StreamExt;
use libflatpak::gio::Cancellable;
use libflatpak::gio::prelude::CancellableExt;
use tokio::sync::Notify;
use zbus::message::Type as MessageType;
use zbus::object_server::{InterfaceRef, SignalEmitter};
use zbus::{Connection, MatchRule, MessageStream, interface};
use zbus::{OwnedVariant, Variant};

use andromeda_rt::logged::Logged;
use andromeda_rt::network::metered;
use andromeda_rt::notify;

use crate::app_files::{Files, Seen};
use crate::catalogue::{self, App, Catalogue, valid_id};
use crate::data;
use crate::flatpak::{self, Installed};
use crate::offers::Offers;
use crate::packages::{self, Distribution, Shelf};
use crate::places::{self, Places};
use crate::queue::{ANDROID, Cancel, Job, Kind, Queue, Row, Source, State};
use crate::snap::{self, Snap};
use crate::trials::{self, Step, Terms, Told, Trial, Trials};
use crate::{access, fdroid, opinions, pictures, shelves, stand_ins, updates};

pub const PATH: &str = "/org/andromeda/Store1";
/// Flathub publishes new versions all day; a catalogue this old is fetched again when something asks for the store.
const FRESH: i64 = 24 * 3600;
const EMIT_INTERVAL: Duration = Duration::from_millis(100);
const MAX_RESULTS: u32 = 200;

/// Errors a window acts on.
#[derive(Debug, zbus::DBusError)]
#[zbus(prefix = "org.andromeda.Store1.Error")]
pub enum Error {
    #[zbus(error)]
    ZBus(zbus::Error),
    /// The app is not in the catalogue, or there is no catalogue yet.
    UnknownApp(String),
    NotInstalled(String),
    /// "reason: message", with the reasons of a failed job.
    Failed(String),
}

type Dict = HashMap<String, OwnedVariant>;

#[derive(Default)]
struct Stock {
    catalogue: Arc<Catalogue>,
    /// Set while a load or a refresh runs.
    busy: bool,
    fetched: i64,
    /// (reason, message) of the last refresh that failed.
    error: Option<(String, String)>,
    /// F-Droid's apps; none without droiduin.
    android: Arc<fdroid::Apps>,
    /// Set while F-Droid is asked.
    android_busy: bool,
    /// Of both, what the places that are on offer.
    offered: Arc<Catalogue>,
    offered_android: Arc<fdroid::Apps>,
}

struct Shared {
    queue: Mutex<Queue>,
    /// Stops the running job.
    cancel: Mutex<Cancellable>,
    /// A job joined the line.
    added: Notify,
    stock: Mutex<Stock>,
    /// Held while the catalogues of Android apps are read from the disk, so the last reader has the newest.
    stocking: Mutex<()>,
    /// Held while the list of the user's own catalogues changes.
    cataloguing: Mutex<()>,
    /// Held while what they offer is worked out. Taken before `shelf` and `stock`.
    places: Mutex<Places>,
    last_use: Mutex<Instant>,
    languages: Vec<String>,
    /// ~/.var/app
    app_data: PathBuf,
    distribution: Option<Distribution>,
    shelf: Mutex<Shelf>,
    terms: Terms,
    /// The installs in line that are trials, and whether the app had no files of its own before.
    trying: Mutex<HashMap<u32, bool>>,
    /// The notices on screen, by the app that goes.
    told: Mutex<HashMap<String, Told>>,
    /// A trial began or ended.
    trials_moved: Notify,
    /// The permissions that `Offer` last told of an app: an install brings no version that wants more.
    offered: Mutex<Offers>,
    /// Held while an app's override file is changed.
    overrides: Mutex<()>,
    /// Held while the file of the trials changes, and while a trial's removal looks and removes. Taken before `queue`.
    trials: Mutex<()>,
    /// The downloaded files that a window shows.
    files: Mutex<Files>,
    /// The file of each install from one that is in line, by the job's number. Taken before `queue`.
    installing: Mutex<HashMap<u32, Seen>>,
}

/// An app of the catalogue that is on this computer, but not from Flathub.
struct Elsewhere {
    id: String,
    source: Source,
    version: String,
    bytes: u64,
    /// The distribution's packages have no sandbox, and a snap has its own.
    permission: &'static str,
    /// What `Job::reference` needs.
    reference: String,
    /// The desktop file that starts it, without ".desktop".
    launch: String,
}

/// What a snap's job has to know: its name, and that it is not confined.
const CLASSIC: &str = " classic";

fn snap_reference(snap: &Snap) -> String {
    format!("{}{}", snap.name, if snap.sandboxed { "" } else { CLASSIC })
}

fn permission(sandboxed: bool) -> &'static str {
    if sandboxed { "snap" } else { "full" }
}

#[derive(Clone)]
pub struct Store(Arc<Shared>);

fn lock<T>(mutex: &Mutex<T>) -> MutexGuard<'_, T> {
    mutex.lock().unwrap_or_else(PoisonError::into_inner)
}

/// `access::refuse`, one at a time: each reads the app's whole file and writes it back.
fn change_access(
    writing: &Mutex<()>,
    overrides: &Path,
    id: &str,
    permission: &str,
    refuse: bool,
) -> anyhow::Result<()> {
    let _one = lock(writing);
    access::refuse(overrides, id, permission, refuse)
}

fn now() -> i64 {
    SystemTime::now().duration_since(UNIX_EPOCH).map_or(0, |d| i64::try_from(d.as_secs()).unwrap_or(i64::MAX))
}

/// Work of `blocking` that has not ended.
static WORKING: AtomicUsize = AtomicUsize::new(0);
/// Long enough after the last call for its answer to have left.
const QUIET: Duration = Duration::from_secs(5);

struct Working;

impl Drop for Working {
    fn drop(&mut self) {
        WORKING.fetch_sub(1, Ordering::SeqCst);
    }
}

/// Blocking work on its own thread; a panic there is an error here.
async fn blocking<T: Send + 'static>(work: impl FnOnce() -> anyhow::Result<T> + Send + 'static) -> anyhow::Result<T> {
    WORKING.fetch_add(1, Ordering::SeqCst);
    let working = Working;
    let done = tokio::task::spawn_blocking(move || {
        let _working = working;
        work()
    });
    done.await.unwrap_or_else(|e| Err(e.into()))
}

fn failed(e: &anyhow::Error) -> Error {
    Error::Failed(format!("{}: {e:#}", flatpak::reason(e)))
}

fn off(place: Source) -> Error {
    Error::Failed(format!("off: {} is turned off", place.name()))
}

/// A dictionary entry; the types put here always convert.
fn put<'a>(dict: &mut Dict, key: &str, value: impl Into<Variant<'a>>) {
    if let Some(value) = OwnedVariant::try_from(value.into()).logged("a value for the bus") {
        dict.insert(key.to_owned(), value);
    }
}

fn describe(app: &App, icon: Option<PathBuf>) -> Dict {
    let mut dict = Dict::new();
    put(&mut dict, "id", app.id.as_str());
    put(&mut dict, "name", app.name.as_str());
    put(&mut dict, "summary", app.summary.as_str());
    put(&mut dict, "developer", app.developer.as_str());
    put(&mut dict, "verified", app.verified);
    put(&mut dict, "version", app.version.as_str());
    put(&mut dict, "released", app.released);
    put(&mut dict, "license", app.license.as_str());
    put(&mut dict, "categories", app.categories.clone());
    put(&mut dict, "source", flatpak::REMOTE);
    put(&mut dict, "icon", icon.map(|i| i.to_string_lossy().into_owned()).unwrap_or_default());
    dict
}

/// An installed app as the catalogue knows it. One that is not in it still has its id for a name.
fn known(catalogue: &Catalogue, id: &str) -> Dict {
    let icon = catalogue::icon(catalogue.dir(), id);
    let own = || App { id: id.to_owned(), name: id.to_owned(), ..App::default() };
    catalogue.get(id).map_or_else(|| describe(&own(), icon.clone()), |app| describe(app, icon.clone()))
}

impl Store {
    pub fn new(app_data: PathBuf) -> Self {
        let languages = catalogue::user_languages();
        Self(Arc::new(Shared {
            queue: Mutex::default(),
            cancel: Mutex::new(Cancellable::new()),
            added: Notify::new(),
            stock: Mutex::default(),
            stocking: Mutex::default(),
            cataloguing: Mutex::default(),
            places: Mutex::new(Places::open(Places::file().unwrap_or_default())),
            last_use: Mutex::new(Instant::now()),
            languages,
            app_data,
            distribution: packages::distribution(),
            shelf: Mutex::default(),
            terms: Terms::get(),
            trying: Mutex::default(),
            told: Mutex::default(),
            trials_moved: Notify::new(),
            offered: Mutex::new(Offers::of_login()),
            overrides: Mutex::default(),
            trials: Mutex::default(),
            files: Mutex::default(),
            installing: Mutex::default(),
        }))
    }

    /// How long nothing asked for anything; zero while a job is in line, the catalogue loads, or a notice is up whose app
    /// goes within the hour.
    pub fn idle(&self) -> Duration {
        let busy = {
            let stock = lock(&self.0.stock);
            stock.busy || stock.android_busy
        };
        if busy || lock(&self.0.queue).busy() || !lock(&self.0.told).is_empty() {
            return Duration::ZERO;
        }
        lock(&self.0.last_use).elapsed()
    }

    /// Nothing is in line, loads or is being answered: an exit now loses nothing.
    pub fn quiet(&self) -> bool {
        WORKING.load(Ordering::SeqCst) == 0 && self.idle() >= QUIET
    }

    fn used(&self) {
        *lock(&self.0.last_use) = Instant::now();
    }

    fn catalogue(&self) -> Arc<Catalogue> {
        self.used();
        lock(&self.0.stock).catalogue.clone()
    }

    /// The Linux apps of the places that are on.
    fn offered(&self) -> Arc<Catalogue> {
        self.used();
        lock(&self.0.stock).offered.clone()
    }

    /// Works out again what is offered, after a list or a place changed. Blocking.
    fn sort_out(&self) {
        let places = lock(&self.0.places);
        let (all, android) = {
            let stock = lock(&self.0.stock);
            (stock.catalogue.clone(), stock.android.clone())
        };
        let index = (!places.on(Source::Flathub) && self.0.distribution.is_some()).then(|| lock(&self.0.shelf).index());
        let linux = places.linux(&all, |id| index.as_ref().is_some_and(|index| index.package(id).is_some()));
        let android = places.android(&android).logged("the Android apps on offer").unwrap_or_default();
        let mut stock = lock(&self.0.stock);
        (stock.offered, stock.offered_android) = (linux, android);
    }

    fn is_on(&self, place: Source) -> bool {
        lock(&self.0.places).on(place)
    }

    /// The rows of `Origins`.
    fn origin_rows(&self) -> Vec<Dict> {
        let (linux, android) = {
            let stock = lock(&self.0.stock);
            (stock.catalogue.clone(), stock.android.clone())
        };
        let places = lock(&self.0.places);
        let row = |place: Source| {
            let (name, apps) = match place {
                Source::System => {
                    let index = lock(&self.0.shelf).index();
                    let here = linux.apps.iter().filter(|app| index.package(&app.id).is_some()).count();
                    (self.0.distribution.as_ref()?.name.as_str(), here)
                }
                Source::FDroid if android::runs() => {
                    let listed = android.from.iter().find(|(from, ..)| from == fdroid::REPO);
                    ("F-Droid", listed.map_or(0, |(.., apps)| *apps))
                }
                Source::Flathub => ("Flathub", linux.apps.len()),
                _ => return None,
            };
            let mut dict = Dict::new();
            put(&mut dict, "id", place.name());
            put(&mut dict, "name", name);
            put(&mut dict, "apps", u32::try_from(apps).unwrap_or(u32::MAX));
            put(&mut dict, "on", places.on(place));
            Some(dict)
        };
        places::ALL.into_iter().filter_map(row).collect()
    }

    fn app(&self, id: &str) -> Result<App, Error> {
        self.catalogue().get(id).cloned().ok_or_else(|| Error::UnknownApp(format!("{id} is not in the catalogue")))
    }

    /// At start: newer catalogues when the ones on disk are old.
    pub async fn keep_fresh(&self, conn: &Connection) {
        tokio::join!(self.keep_flathub_fresh(conn), self.keep_fdroid_fresh(conn));
    }

    async fn keep_flathub_fresh(&self, conn: &Connection) {
        let age = now() - lock(&self.0.stock).fetched;
        if (0..FRESH).contains(&age) {
            return;
        }
        // Without any catalogue the store is empty, so that one download is worth a metered network.
        if !lock(&self.0.stock).catalogue.apps.is_empty() && metered().await {
            log::info!("the catalogue is old; not fetched on a metered network");
            return;
        }
        self.fetch(conn).await;
    }

    /// Updates of kept apps that the last run did not see end. Before the name is taken, so before any other job.
    pub async fn finish_updates(&self) {
        blocking(|| updates::finish(&updates::Notes::file()?)).await.logged("the updates that were cut off");
    }

    /// Reads the catalogue on disk. Before the name is taken, so the call that started the daemon finds it.
    pub async fn load(&self) {
        let languages = self.0.languages.clone();
        let found = blocking(move || {
            let Some((dir, fetched)) = flatpak::catalogue_dir() else { return Ok(None) };
            Ok(Some((Catalogue::load(&dir, &languages)?, fetched)))
        });
        match found.await {
            Ok(Some((catalogue, fetched))) => {
                log::info!("{} apps in the catalogue", catalogue.apps.len());
                {
                    let mut stock = lock(&self.0.stock);
                    stock.catalogue = Arc::new(catalogue);
                    stock.fetched = fetched;
                }
                let this = self.clone();
                blocking(move || {
                    this.sort_out();
                    Ok(())
                })
                .await
                .logged("what is on offer");
            }
            Ok(None) => log::info!("no catalogue on disk yet"),
            Err(e) => log::warn!("catalogue: {e:#}"),
        }
    }

    /// Fetches the catalogue unless that already runs.
    async fn fetch(&self, conn: &Connection) {
        {
            let mut stock = lock(&self.0.stock);
            if stock.busy {
                return;
            }
            stock.busy = true;
        }
        self.emit_catalogue(conn).await;
        let answer = blocking(|| flatpak::refresh(&Cancellable::new())).await;
        if let Err(e) = &answer {
            log::warn!("fetch the catalogue: {e:#}");
        }
        lock(&self.0.stock).error = answer.as_ref().err().map(|e| (flatpak::reason(e).to_owned(), format!("{e:#}")));
        if answer.is_ok() {
            self.load().await;
        }
        lock(&self.0.stock).busy = false;
        self.used();
        self.emit_catalogue(conn).await;
    }

    async fn iface(conn: &Connection) -> Option<InterfaceRef<Self>> {
        conn.object_server().interface::<_, Self>(PATH).await.logged("the store's own object")
    }

    async fn emit_catalogue(&self, conn: &Connection) {
        if let Some(iface) = Self::iface(conn).await {
            self.catalogue_state_changed(iface.signal_emitter()).await.logged("emit catalogue_state_changed");
        }
    }

    async fn emit_jobs(&self, conn: &Connection) {
        if let Some(iface) = Self::iface(conn).await {
            self.jobs_changed(iface.signal_emitter()).await.logged("emit jobs_changed");
        }
    }

    /// What a review says about this computer: the language and the distribution's name.
    fn origin(&self) -> (String, String) {
        let locale = self.0.languages.first().cloned().unwrap_or_else(|| "en".to_owned());
        let distribution = self.0.distribution.as_ref().map_or("Linux", |d| d.name.as_str());
        (locale, distribution.to_owned())
    }

    /// The apps of the catalogue that the distribution's packages or snaps brought. Blocking.
    fn elsewhere(&self, catalogue: &Catalogue) -> Vec<Elsewhere> {
        let mut found = Vec::new();
        if let Some(distribution) = &self.0.distribution {
            let index = lock(&self.0.shelf).index();
            let apps: Vec<(&str, &str)> =
                catalogue.apps.iter().filter_map(|a| Some((a.id.as_str(), index.package(&a.id)?))).collect();
            let names: Vec<&str> = apps.iter().map(|(_, package)| *package).collect();
            let here =
                packages::here(distribution.manager, &names).logged("the installed packages").unwrap_or_default();
            found.extend(apps.iter().filter_map(|(id, package)| {
                let (version, bytes) = here.get(*package)?.clone();
                let launch = index.app(id)?.launch.clone();
                let (id, reference) = ((*id).to_owned(), String::new());
                Some(Elsewhere { id, source: Source::System, version, bytes, permission: "full", reference, launch })
            }));
        }
        if snap::is_here() {
            for snap in snap::installed().logged("the installed snaps").unwrap_or_default() {
                let known = |a: &&App| snap.ids.contains(&andromeda_packages::plain(&a.id));
                if let Some(app) = catalogue.apps.iter().find(known)
                    && !found.iter().any(|f| f.id == app.id)
                {
                    found.push(Elsewhere {
                        id: app.id.clone(),
                        source: Source::Snap,
                        version: snap.version.clone(),
                        bytes: snap.bytes,
                        permission: permission(snap.sandboxed),
                        reference: snap_reference(&snap),
                        launch: snap.launch,
                    });
                }
            }
        }
        found
    }

    /// Puts the removal of apps in line, each where it came from. Only this user's own wait `wait`: the others ask for
    /// the password, which is the time to think again.
    async fn take_away(
        &self,
        ids: &[String],
        data: bool,
        wait: Duration,
        conn: &Connection,
    ) -> Result<Vec<u32>, Error> {
        let flathub: HashSet<String> = self.installed().await?.into_iter().map(|app| app.0).collect();
        let mut elsewhere = Vec::new();
        let (from_file, others): (Vec<_>, Vec<_>) =
            ids.iter().filter(|id| !flathub.contains(*id)).cloned().partition(|id| id.contains('/'));
        if !others.is_empty() {
            let (this, catalogue) = (self.clone(), self.catalogue());
            elsewhere = blocking(move || Ok(this.elsewhere(&catalogue))).await.map_err(|e| failed(&e))?;
        }
        let this = self.clone();
        let from_file =
            blocking(move || Ok(from_file.into_iter().filter(|id| this.is_from_file(id)).collect::<Vec<_>>()));
        let from_file = from_file.await.map_err(|e| failed(&e))?;
        let mut plan = Vec::new();
        for id in ids {
            if flathub.contains(id) {
                plan.push((Source::Flathub, id, String::new()));
            } else if let Some(app) = elsewhere.iter().find(|app| app.id == *id) {
                plan.push((app.source, id, app.reference.clone()));
            } else if from_file.contains(id) {
                plan.push((Source::File, id, String::new()));
            } else {
                return Err(Error::NotInstalled(format!("{id} is not installed")));
            }
        }
        let jobs = {
            let mut queue = lock(&self.0.queue);
            let mut add = |(source, id, reference): (Source, &String, String)| {
                let number = queue.add_from(source, Kind::Remove { data }, id, &reference);
                if from_file::waits(source, id) && !wait.is_zero() {
                    queue.hold(number, wait);
                }
                number
            };
            plan.into_iter().map(&mut add).collect()
        };
        self.used();
        self.0.added.notify_one();
        self.emit_jobs(conn).await;
        Ok(jobs)
    }

    /// Puts a job for an app that is here in line.
    async fn change(&self, kind: Kind, id: &str, accepted: Vec<String>, conn: &Connection) -> Result<u32, Error> {
        if id.starts_with(ANDROID) {
            let (apps, app) = (self.android(), id.to_owned());
            let newer = kind == Kind::Update
                && blocking(move || Ok(android::has_update(&apps, &app))).await.map_err(|e| failed(&e))?;
            if !newer {
                return Err(Error::NotInstalled(format!("{id} has no such version")));
            }
            let number = lock(&self.0.queue).add_from(Source::FDroid, kind, id, "");
            self.0.added.notify_one();
            self.emit_jobs(conn).await;
            return Ok(number);
        }
        if !valid_id(id) || !self.installed().await?.iter().any(|app| app.0 == id) {
            return Err(Error::NotInstalled(format!("{id} is not installed")));
        }
        self.used();
        let number = {
            // One lock for both: the job must not start without the words.
            let mut queue = lock(&self.0.queue);
            let number = queue.add(kind, id, "");
            queue.accept(number, accepted);
            number
        };
        self.0.added.notify_one();
        self.emit_jobs(conn).await;
        Ok(number)
    }

    /// Puts an install of a Linux app from `source` in line.
    async fn enqueue_from(&self, id: &str, source: Source) -> Result<u32, Error> {
        if !self.is_on(source) {
            return Err(off(source));
        }
        let app = self.app(id)?;
        let reference = match source {
            Source::File | Source::FDroid => {
                return Err(Error::Failed("other: InstallFile takes files".to_owned()));
            }
            Source::Flathub => app.reference.clone(),
            Source::System => {
                let (this, id) = (self.clone(), app.id.clone());
                let find = move || packages::package(&lock(&this.0.shelf).index(), &id);
                blocking(find).await.map_err(|e| failed(&e))?;
                String::new()
            }
            Source::Snap => {
                let id = app.id.clone();
                let found = blocking(move || snap::find(&id)).await.map_err(|e| failed(&e))?;
                snap_reference(&found.ok_or_else(|| Error::Failed(format!("gone: no snap has {}", app.id)))?)
            }
        };
        Ok(self.enqueue_install(source, &app.id, &reference))
    }

    /// Puts an install that a person asked for in line. A trial of the app that waits or runs becomes this install: the
    /// last wish counts.
    fn enqueue_install(&self, source: Source, app: &str, reference: &str) -> u32 {
        self.used();
        let number = {
            // One lock for both, as in `try_out`: the job must not end as a trial in between.
            let mut trying = lock(&self.0.trying);
            let number = lock(&self.0.queue).add_from(source, Kind::Install, app, reference);
            trying.remove(&number);
            number
        };
        self.0.added.notify_one();
        number
    }

    fn enqueue(&self, kind: Kind, app: &str, reference: &str) -> u32 {
        self.used();
        let number = lock(&self.0.queue).add(kind, app, reference);
        self.0.added.notify_one();
        number
    }

    /// Runs the jobs one after the other, for as long as the daemon lives.
    pub async fn work(&self, conn: Connection) {
        loop {
            let next = {
                // One lock for both: a cancel right after the start must reach this job and no other.
                let mut cancel = lock(&self.0.cancel);
                let job = lock(&self.0.queue).start();
                *cancel = Cancellable::new();
                job.map(|job| (job, cancel.clone()))
            };
            let Some((job, cancel)) = next else {
                let due = lock(&self.0.queue).due();
                let held = async {
                    match due {
                        Some(at) => tokio::time::sleep_until(at.into()).await,
                        None => std::future::pending().await,
                    }
                };
                tokio::select! {
                    () = self.0.added.notified() => {}
                    () = held => {}
                }
                continue;
            };
            self.emit_jobs(&conn).await;
            let Some(state) = self.run(&conn, &job, cancel).await else {
                // A trial's removal that was not due any more: the trials stay as they are, for another look.
                self.emit_jobs(&conn).await;
                continue;
            };
            log::info!("{} {}: {}", job.kind.name(), job.app, state.name());
            let done = state == State::Done;
            lock(&self.0.queue).end(job.number, state);
            self.settle_trial(&job, done, &conn).await;
            self.used();
            self.emit_jobs(&conn).await;
            if let Some(iface) = Self::iface(&conn).await {
                Self::installed_changed(iface.signal_emitter()).await.logged("emit installed_changed");
            }
        }
    }

    /// A job ended: a trial begins with its install, and is over with a removal.
    async fn settle_trial(&self, job: &Job, done: bool, conn: &Connection) {
        let begun = lock(&self.0.trying).remove(&job.number);
        let answer = match (job.kind, begun) {
            (Kind::Install, Some(fresh)) if done => {
                let day = i64::try_from(self.0.terms.day.as_secs()).unwrap_or(i64::MAX);
                let trial = Trial { id: job.app.clone(), ends: now().saturating_add(day), fresh };
                let this = self.clone();
                let answer = blocking(move || {
                    let _trials = lock(&this.0.trials);
                    Trials::open(&Trials::file()?).begin(&trial)
                })
                .await;
                trials::arm(conn, true).await;
                answer
            }
            // Gone, or installed for good: a record of an earlier trial must not take it later.
            (Kind::Install, None) | (Kind::Remove { .. }, _) if done => {
                self.end_trial(&job.app, false, conn).await.map(|_| ())
            }
            // It could not go: another notice, and an hour later another try.
            (Kind::Remove { .. }, _) => {
                self.take_down(&job.app, conn).await;
                Ok(())
            }
            _ => Ok(()),
        };
        answer.logged("the trials");
        self.0.trials_moved.notify_one();
    }

    /// The app is no trial any more, because it stays (`kept`) or because it is gone. False when it was none, and when
    /// there is nothing left to keep.
    async fn end_trial(&self, id: &str, kept: bool, conn: &Connection) -> anyhow::Result<bool> {
        let (this, app) = (self.clone(), id.to_owned());
        let (was, left) = blocking(move || {
            // A removal of the trial that runs has either not looked yet, or the app is gone once this is held.
            let _trials = lock(&this.0.trials);
            let gone = kept && !flatpak::installed()?.iter().any(|here| here.0 == app);
            if kept {
                lock(&this.0.queue).drop_trial_removal(&app);
            }
            let trials = Trials::open(&Trials::file()?);
            Ok((!gone && trials.end(&app)?, trials.all().len()))
        })
        .await?;
        self.take_down(id, conn).await;
        if was && left == 0 {
            trials::arm(conn, false).await;
        }
        Ok(was)
    }

    async fn take_down(&self, id: &str, conn: &Connection) {
        let told = lock(&self.0.told).remove(id);
        if let Some(told) = told {
            notify::close(conn, told.notice).await.logged("close the notice of a trial");
        }
    }

    async fn buttons(conn: &Connection) -> zbus::Result<MessageStream> {
        let rule = MatchRule::builder()
            .msg_type(MessageType::Signal)
            .sender(notify::NAME)
            .path(notify::PATH)
            .interface(notify::NAME);
        MessageStream::for_match_rule(rule.member("ActionInvoked").build()?, conn, None).await
    }

    /// Tells when an app's day is nearly over and removes it when it is, for as long as the daemon lives.
    pub async fn watch_trials(&self, conn: &Connection) {
        let mut buttons = Self::buttons(conn).await.logged("the buttons of the notices");
        loop {
            self.look_at_trials(conn).await.logged("the trials");
            let pressed = async {
                match &mut buttons {
                    Some(stream) => stream.next().await,
                    None => std::future::pending().await,
                }
            };
            tokio::select! {
                () = tokio::time::sleep(self.0.terms.look()) => {}
                () = self.0.trials_moved.notified() => {}
                press = pressed => match press {
                    Some(Ok(message)) => self.pressed(&message, conn).await,
                    Some(Err(e)) => log::warn!("a button of a notice: {e}"),
                    None => buttons = None,
                },
            }
        }
    }

    /// "Keep it" on the notice of a trial.
    async fn pressed(&self, message: &zbus::Message, conn: &Connection) {
        let Ok((notice, key)) = message.body().deserialize::<(u32, String)>() else { return };
        let app = lock(&self.0.told).iter().find(|(_, told)| told.notice == notice).map(|(app, _)| app.clone());
        if let (Some(app), trials::KEEP) = (app, key.as_str()) {
            self.keep_trial(&app, conn).await.logged("keep a tried app");
        }
    }

    async fn keep_trial(&self, id: &str, conn: &Connection) -> anyhow::Result<bool> {
        let was = self.end_trial(id, true, conn).await?;
        self.emit_jobs(conn).await;
        if let Some(iface) = Self::iface(conn).await {
            Self::installed_changed(iface.signal_emitter()).await.logged("emit installed_changed");
        }
        Ok(was)
    }

    async fn look_at_trials(&self, conn: &Connection) -> anyhow::Result<()> {
        let found = blocking(|| {
            let file = Trials::file()?;
            if !file.exists() {
                return Ok(None);
            }
            let here: HashSet<String> = flatpak::installed()?.into_iter().map(|app| app.0).collect();
            Ok(Some((Trials::open(&file).all(), here, trials::open_apps())))
        });
        let Some((all, here, open)) = found.await? else { return Ok(()) };
        for trial in all {
            // A removal takes the app before its files; the trial is over when both are gone.
            if lock(&self.0.queue).works_on(&trial.id) {
                continue;
            }
            if !here.contains(&trial.id) {
                // Another program removed it.
                self.end_trial(&trial.id, false, conn).await?;
                continue;
            }
            let told = lock(&self.0.told).get(&trial.id).copied();
            match trials::step(&trial, told.as_ref(), self.0.terms, now()) {
                Step::Wait => {}
                Step::Tell => {
                    let catalogue = lock(&self.0.stock).catalogue.clone();
                    let name = catalogue.get(&trial.id).map_or(trial.id.as_str(), |app| app.name.as_str());
                    let icon = catalogue::icon(catalogue.dir(), &trial.id);
                    let icon = icon.map(|i| i.to_string_lossy().into_owned()).unwrap_or_default();
                    // Without a notice on screen nothing goes.
                    let notice = trials::tell(conn, &trial, name, &icon).await.context("the notice")?;
                    lock(&self.0.told).insert(trial.id, Told { at: Instant::now(), notice });
                }
                Step::End if open.contains(&trial.id) => {}
                Step::End => {
                    let added = lock(&self.0.queue).add_trial_removal(&trial.id, trial.fresh).is_some();
                    if added {
                        self.used();
                        self.0.added.notify_one();
                        self.emit_jobs(conn).await;
                    }
                }
            }
        }
        Ok(())
    }

    /// Removes a Flathub app. A trial's removal looks first, while nothing can end the trial: false when it is not due
    /// any more, and then nothing is touched. Blocking.
    fn remove_app(&self, job: &Job, data: bool, cancel: &Cancellable) -> anyhow::Result<bool> {
        let _trials = job.trial.then(|| lock(&self.0.trials));
        if job.trial {
            let tried = Trials::open(&Trials::file()?).all().iter().any(|trial| trial.id == job.app);
            let due = tried && !trials::open_apps().contains(&job.app);
            if !lock(&self.0.queue).proceed(job.number, due) {
                return Ok(false);
            }
        }
        flatpak::remove(&job.app, cancel)?;
        if let Err(e) = updates::forget(&job.app) {
            log::warn!("{}: {e:#}", job.app);
        }
        if data {
            data::delete(&self.0.app_data, &job.app)?;
        }
        Ok(true)
    }

    /// How the job ended; `None` for a trial's removal that was not due any more, which the queue has ended.
    async fn run(&self, conn: &Connection, job: &Job, cancel: Cancellable) -> Option<State> {
        let moved = Arc::new(AtomicBool::new(false));
        let progress = {
            let (this, number, moved) = (self.clone(), job.number, moved.clone());
            move |done, total| {
                if lock(&this.0.queue).progress(number, done, total) {
                    moved.store(true, Ordering::Relaxed);
                }
            }
        };
        let mut work: Pin<Box<dyn Future<Output = Option<State>> + Send>> = if job.source == Source::System {
            let (id, install) = (job.app.clone(), job.kind == Kind::Install);
            Box::pin(async move { Some(packages::change(&id, install, progress).await) })
        } else if job.source == Source::File {
            let (this, job) = (self.clone(), job.clone());
            Box::pin(async move { Some(this.run_file(&job, cancel, progress).await) })
        } else {
            let name = format!("{} {}", job.kind.name(), job.app);
            let (this, job, stop) = (self.clone(), job.clone(), cancel.clone());
            let done = blocking(move || {
                let cancel = stop;
                if job.source == Source::FDroid {
                    return this.install_android(&job.app, || cancel.is_cancelled(), progress).map(|()| true);
                }
                if job.source == Source::Snap {
                    let name = job.reference.strip_suffix(CLASSIC);
                    let sandboxed = name.is_none();
                    let snap = Snap { name: name.unwrap_or(&job.reference).to_owned(), sandboxed, ..Snap::default() };
                    return snap::change(&snap, job.kind == Kind::Install, &cancel, progress).map(|()| true);
                }
                let done = match job.kind {
                    Kind::Install => {
                        let shown = lock(&this.0.offered).shown(&job.app);
                        flatpak::install(&job.reference, shown, &cancel, progress)
                    }
                    Kind::Update => {
                        let notes = updates::Notes::file()?;
                        updates::update(&job.app, &notes, &job.accepted, &cancel, Box::new(progress))
                    }
                    Kind::Back => updates::go_back(&job.app, &updates::Notes::file()?, &cancel, Box::new(progress)),
                    Kind::Shared => updates::update_shared(&cancel, progress),
                    Kind::Remove { data } => return this.remove_app(&job, data, &cancel),
                };
                done.map(|()| true)
            });
            Box::pin(async move {
                match done.await {
                    Ok(went) => went.then_some(State::Done),
                    Err(e) if cancel.is_cancelled() || e.is::<snap::Dismissed>() => Some(State::Cancelled),
                    Err(e) => {
                        log::warn!("{name}: {e:#}");
                        Some(State::Failed(flatpak::reason(&e), format!("{e:#}")))
                    }
                }
            })
        };
        let mut tick = tokio::time::interval(EMIT_INTERVAL);
        loop {
            tokio::select! {
                state = &mut work => break state,
                _ = tick.tick() => {
                    if moved.swap(false, Ordering::Relaxed) {
                        self.emit_jobs(conn).await;
                    }
                }
            }
        }
    }

    /// At shutdown: a half download stays in Flatpak's cache and the app is either whole or not there.
    pub fn stop(&self) {
        lock(&self.0.cancel).cancel();
    }
}

#[interface(name = "org.andromeda.Store1")]
impl Store {
    /// (state: empty | loading | ready | failed, apps in the catalogue, when Flathub's file was fetched in unix
    /// seconds, reason and message of the last fetch that failed). "failed" can still have apps: the last good file.
    #[zbus(property)]
    fn catalogue_state(&self) -> (String, u32, i64, String, String) {
        let stock = lock(&self.0.stock);
        let count = u32::try_from(stock.catalogue.apps.len()).unwrap_or(u32::MAX);
        let state = match (&stock.error, stock.busy) {
            (_, true) => "loading",
            (Some(_), _) => "failed",
            (None, _) if count == 0 => "empty",
            _ => "ready",
        };
        let (reason, message) = stock.error.clone().unwrap_or_default();
        (state.to_owned(), count, stock.fetched, reason, message)
    }

    /// Every job in line and the last 20 that ended, oldest first.
    #[zbus(property)]
    fn jobs(&self) -> Vec<Row> {
        lock(&self.0.queue).rows()
    }

    /// An install or a removal ended: ask `Installed` again.
    #[zbus(signal)]
    async fn installed_changed(emitter: &SignalEmitter<'_>) -> zbus::Result<()>;

    /// Fetches the catalogue again and returns at once; `CatalogueState` tells the rest.
    fn refresh(&self, #[zbus(connection)] conn: &Connection) {
        self.used();
        let (this, conn) = (self.clone(), conn.clone());
        tokio::spawn(async move { tokio::join!(this.fetch(&conn), this.fetch_fdroid(&conn)) });
    }

    /// Where Android apps come from: address, name, apps (how many), own (the user added it). F-Droid is the first.
    async fn catalogues(&self) -> Result<Vec<Dict>, Error> {
        let this = self.clone();
        blocking(move || Ok(this.catalogue_rows())).await.map_err(|e| failed(&e))
    }

    /// Adds a catalogue of F-Droid's kind by the link it gives, with its fingerprint. Returns once its apps are there.
    /// Reasons: link, fingerprint, known, network, runner.
    async fn add_catalogue(&self, link: &str, #[zbus(connection)] conn: &Connection) -> Result<(), Error> {
        self.used();
        let (this, link) = (self.clone(), link.to_owned());
        blocking(move || this.take_in(&link)).await.map_err(|e| failed(&e))?;
        self.emit_catalogue(conn).await;
        Ok(())
    }

    /// Takes back a catalogue the user added. Its apps stay, without updates.
    async fn remove_catalogue(&self, address: &str, #[zbus(connection)] conn: &Connection) -> Result<(), Error> {
        self.used();
        let (this, address) = (self.clone(), address.to_owned());
        blocking(move || this.give_up(&address)).await.map_err(|e| failed(&e))?;
        self.emit_catalogue(conn).await;
        Ok(())
    }

    /// The places with a switch: id (flathub | system | f-droid), name, apps (how many it has), on. Without droiduin
    /// there is no F-Droid, and without a known distribution no system.
    async fn origins(&self) -> Result<Vec<Dict>, Error> {
        let this = self.clone();
        blocking(move || Ok(this.origin_rows())).await.map_err(|e| failed(&e))
    }

    /// Turns a place on or off. One that is off offers nothing: no search, shelf or install finds its apps. Those that
    /// are here stay, with their updates.
    async fn set_origin(&self, id: &str, on: bool, #[zbus(connection)] conn: &Connection) -> Result<(), Error> {
        self.used();
        let (this, id) = (self.clone(), id.to_owned());
        let change = move || {
            lock(&this.0.places).set(&id, on)?;
            this.sort_out();
            Ok(())
        };
        blocking(change).await.map_err(|e| failed(&e))?;
        self.emit_catalogue(conn).await;
        Ok(())
    }

    /// Apps for a name, a word or a job like "edit photos", the best first.
    async fn search(&self, query: &str, limit: u32) -> Result<Vec<Dict>, Error> {
        let (catalogue, android, query) = (self.offered(), self.offered_android(), query.to_owned());
        let limit = usize::try_from(limit.clamp(1, MAX_RESULTS)).unwrap_or(1);
        blocking(move || {
            let describe = |app: &App| {
                android::describe(&android, app)
                    .unwrap_or_else(|| describe(app, catalogue::icon(catalogue.dir(), &app.id)))
            };
            let (program, stand_ins) = catalogue.instead_of(&query).unwrap_or_default();
            let mut apps: Vec<Dict> = Vec::new();
            for app in stand_ins.iter().take(limit) {
                let mut dict = describe(app);
                put(&mut dict, "instead-of", program);
                apps.push(dict);
            }
            let found = catalogue::search(catalogue.apps.iter().chain(&android.catalogue.apps), &query, limit);
            let rest = limit - apps.len();
            apps.extend(found.into_iter().filter(|a| stand_ins.iter().all(|s| s.id != a.id)).take(rest).map(describe));
            Ok(apps)
        })
        .await
        .map_err(|e| failed(&e))
    }

    /// The places of the store and how many apps stand in each.
    fn places(&self) -> Vec<(String, u32)> {
        let catalogue = self.offered();
        let mut counts: HashMap<&str, u32> = HashMap::new();
        for app in &catalogue.apps {
            *counts.entry(shelves::place(app)).or_default() += 1;
        }
        shelves::PLACES.iter().map(|p| ((*p).to_owned(), counts.get(p).copied().unwrap_or(0))).collect()
    }

    /// The jobs apps are compared for: (task, place, the apps, the closest first). A task without a choice is left out.
    fn tasks(&self) -> Vec<(String, String, Vec<String>)> {
        let catalogue = self.offered();
        let row = |task: &shelves::Task| {
            let apps: Vec<String> = shelves::compared(task, &catalogue).iter().map(|a| a.id.clone()).collect();
            (!apps.is_empty()).then(|| (task.id.to_owned(), task.place.to_owned(), apps))
        };
        shelves::TASKS.iter().filter_map(row).collect()
    }

    /// Apps by id, with the keys of `Search`. One that is not in the catalogue is left out.
    async fn apps(&self, ids: Vec<String>) -> Result<Vec<Dict>, Error> {
        let (catalogue, android, offered) = (self.catalogue(), self.android(), self.offered_android());
        blocking(move || {
            let find = |id: &String| {
                let linux = || catalogue.get(id).map(|app| describe(app, catalogue::icon(catalogue.dir(), &app.id)));
                [&offered, &android]
                    .into_iter()
                    .find_map(|apps| apps.catalogue.get(id).and_then(|app| android::describe(apps, app)))
                    .or_else(linux)
            };
            Ok(ids.iter().take(MAX_RESULTS as usize).filter_map(find).collect())
        })
        .await
        .map_err(|e| failed(&e))
    }

    /// The apps of a place, or of all for "": (how many there are, a part of them with the keys of `Search`).
    /// `order`: "new", "kept" (published by its makers, then the latest release) or "name".
    async fn browse(&self, place: &str, order: &str, offset: u32, limit: u32) -> Result<(u32, Vec<Dict>), Error> {
        let (catalogue, place, order) = (self.offered(), place.to_owned(), order.to_owned());
        blocking(move || {
            let apps = shelves::browse(&catalogue, &place, &order, now());
            let part = apps.iter().skip(offset as usize).take(limit.min(MAX_RESULTS) as usize);
            let part = part.map(|app| describe(app, catalogue::icon(catalogue.dir(), &app.id))).collect();
            Ok((u32::try_from(apps.len()).unwrap_or(u32::MAX), part))
        })
        .await
        .map_err(|e| failed(&e))
    }

    /// Apps that go with the ones in `ids`, the closest first, without those that are installed.
    async fn similar(&self, ids: Vec<String>, limit: u32) -> Result<Vec<Dict>, Error> {
        let catalogue = self.offered();
        blocking(move || {
            let known: HashSet<String> = flatpak::installed()?.into_iter().map(|app| app.0).collect();
            let found = shelves::similar(&catalogue, &ids, &known, limit.min(MAX_RESULTS) as usize);
            Ok(found.into_iter().map(|app| describe(app, catalogue::icon(catalogue.dir(), &app.id))).collect())
        })
        .await
        .map_err(|e| failed(&e))
    }

    /// The file of a screenshot of `AppPage`, fetched from Flathub when it is not on disk yet.
    async fn picture(&self, address: &str) -> Result<String, Error> {
        self.used();
        let (address, android) = (address.to_owned(), self.android());
        let file =
            blocking(move || pictures::picture(&pictures::folder(), &address, |address| android.has_file(address)));
        let file = file.await.map_err(|e| failed(&e))?;
        Ok(file.to_string_lossy().into_owned())
    }

    /// Whether the store may ask Flathub for download counts and GNOME's service (ODRS) for ratings: unasked, yes or no.
    async fn opinions(&self) -> Result<String, Error> {
        let answer = blocking(opinions::allowed).await.map_err(|e| failed(&e))?;
        Ok(answer.map_or("unasked", |yes| if yes { "yes" } else { "no" }).to_owned())
    }

    /// The person's answer to that. Until it is yes, the four calls below fail and contact nobody.
    async fn allow_opinions(&self, yes: bool) -> Result<(), Error> {
        blocking(move || opinions::allow(yes)).await.map_err(|e| failed(&e))
    }

    /// How often Flathub sent the app out: (in the last month, in all). Flathub is asked at most once a day for an app, and
    /// only by this call, so a window asks when somebody opens the app's page.
    async fn downloads(&self, id: &str) -> Result<(u64, u64), Error> {
        let app = self.app(id)?;
        blocking(move || {
            opinions::check_allowed()?;
            opinions::downloads(&opinions::folder(), &app.id)
        })
        .await
        .map_err(|e| failed(&e))
    }

    /// What people think of the app, from the ratings service that GNOME runs (ODRS), asked at most once a day and without
    /// an identity: (how many gave 1, 2, 3, 4 and 5 stars, reviews). A review has stars (u), title, text, name, version,
    /// at (unix seconds) and mine (it was written here).
    async fn reviews(&self, id: &str) -> Result<(Vec<u64>, Vec<Dict>), Error> {
        let (app, languages) = (self.app(id)?, self.0.languages.clone());
        let (stars, reviews) = blocking(move || {
            opinions::check_allowed()?;
            opinions::reviews(&opinions::folder(), &opinions::Own::file()?, &app.id, &languages)
        })
        .await
        .map_err(|e| failed(&e))?;
        let row = |review: opinions::Review| {
            let mut dict = Dict::new();
            put(&mut dict, "stars", review.stars);
            put(&mut dict, "title", review.title);
            put(&mut dict, "text", review.text);
            put(&mut dict, "name", review.name);
            put(&mut dict, "version", review.version);
            put(&mut dict, "at", review.at);
            put(&mut dict, "mine", review.mine);
            dict
        };
        Ok((stars.to_vec(), reviews.into_iter().map(row).collect()))
    }

    /// Publishes a review of an app that is here, for everybody to read: 1 to 5 stars, a title, a text and the name to
    /// show. With it go the app's version, the language and the distribution's name.
    async fn write_review(&self, id: &str, stars: u32, title: &str, text: &str, name: &str) -> Result<(), Error> {
        let app = self.app(id)?;
        let this = self.clone();
        let (title, text, name) = (title.to_owned(), text.to_owned(), name.to_owned());
        blocking(move || {
            opinions::check_allowed()?;
            let here = flatpak::installed()?.into_iter().find(|a| a.0 == app.id).map(|a| a.2);
            let elsewhere = || this.elsewhere(&Catalogue::of(vec![app.clone()])).pop().map(|e| e.version);
            let version = here.or_else(elsewhere).ok_or_else(|| flatpak::not_installed(&app.id))?;
            let review = opinions::Review { stars, title, text, name, version, at: now(), mine: true };
            let (locale, distribution) = this.origin();
            opinions::write(&opinions::folder(), &opinions::Own::file()?, &app.id, &review, &locale, &distribution)
        })
        .await
        .map_err(|e| failed(&e))
    }

    /// Takes a review that was written here off the service.
    async fn take_back_review(&self, id: &str) -> Result<(), Error> {
        let (app, this) = (self.app(id)?, self.clone());
        blocking(move || {
            opinions::check_allowed()?;
            let (locale, distribution) = this.origin();
            opinions::take_back(&opinions::folder(), &opinions::Own::file()?, &app.id, &locale, &distribution)
        })
        .await
        .map_err(|e| failed(&e))
    }

    /// The permissions of `Offer` that the user took from an app, without ":ro". Also for an app that is not installed.
    async fn refused(&self, id: &str) -> Result<Vec<String>, Error> {
        self.used();
        let id = id.to_owned();
        blocking(move || access::refused(&flatpak::overrides()?, &id)).await.map_err(|e| failed(&e))
    }

    /// Takes one permission from an app, or gives it back. It counts from the app's next start.
    async fn refuse(&self, id: &str, permission: &str, refuse: bool) -> Result<(), Error> {
        self.used();
        let (this, id, permission) = (self.clone(), id.to_owned(), permission.to_owned());
        let change = move || change_access(&this.0.overrides, &flatpak::overrides()?, &id, &permission, refuse);
        blocking(change).await.map_err(|e| failed(&e))
    }

    /// One app's page, from the disk: the keys of `Search` with description, release-notes, screenshots and links.
    async fn app_page(&self, id: &str) -> Result<Dict, Error> {
        if self.android().offer(id).is_some() {
            let (this, id) = (self.clone(), id.to_owned());
            return blocking(move || this.android_page(&id)).await.map_err(|e| failed(&e));
        }
        let (app, catalogue, languages) = (self.app(id)?, self.catalogue(), self.0.languages.clone());
        blocking(move || {
            let details = catalogue::read_details(catalogue.dir(), &app.id, &languages)?;
            let mut dict = describe(&app, catalogue::icon(catalogue.dir(), &app.id));
            put(&mut dict, "description", details.description);
            put(&mut dict, "release-notes", details.release_notes);
            put(&mut dict, "screenshots", details.screenshots);
            put(&mut dict, "links", details.links);
            Ok(dict)
        })
        .await
        .map_err(|e| failed(&e))
    }

    /// Asks Flathub what an install brings, with everything the app needs that is not here yet: (bytes to download,
    /// bytes on disk, the part of the download that other apps use too, permissions). The permissions are words like
    /// "files:home", "files:xdg-download:ro", "network", "sockets:pulseaudio"; none means fully sandboxed.
    /// Of an Android app only the download is known, and its one word is "android": it asks when it needs something.
    async fn offer(&self, id: &str) -> Result<(u64, u64, u64, Vec<String>), Error> {
        if let Some(offer) = self.android_with(id).offer(id) {
            return Ok((offer.file.size, 0, 0, vec!["android".to_owned()]));
        }
        let app = self.app(id)?;
        let offer = blocking(move || flatpak::offer(&app.reference)).await.map_err(|e| failed(&e))?;
        lock(&self.0.offered).show(app.id, offer.permissions.clone());
        Ok((offer.download, offer.installed, offer.shared, offer.permissions))
    }

    /// The Flatpak apps on this computer by name: (id, name, version, scope: user | system, source, bytes on disk).
    async fn installed(&self) -> Result<Vec<Installed>, Error> {
        self.used();
        blocking(flatpak::installed).await.map_err(|e| failed(&e))
    }

    /// Puts an install from Flathub, or of an Android app from F-Droid, in line and returns the job's number. Only apps
    /// of the catalogues; for this user, so without a password. With Flathub off it is the distribution's package, for
    /// everyone and with the administrator's password.
    async fn install(&self, id: &str, #[zbus(connection)] conn: &Connection) -> Result<u32, Error> {
        let number = if self.android().offer(id).is_some() {
            if self.offered_android().offer(id).is_none() {
                return Err(off(Source::FDroid));
            }
            self.enqueue_install(Source::FDroid, id, "")
        } else if self.is_on(Source::Flathub) {
            let app = self.app(id)?;
            self.enqueue_install(Source::Flathub, &app.id, &app.reference)
        } else {
            self.enqueue_from(id, Source::System).await?
        };
        self.emit_jobs(conn).await;
        Ok(number)
    }

    /// Puts an install in line for a day: then the app goes again, with its own files if it had none before. A notice
    /// comes an hour before, and `KeepTried` makes it stay.
    async fn try_out(&self, id: &str, #[zbus(connection)] conn: &Connection) -> Result<u32, Error> {
        if !self.is_on(Source::Flathub) {
            return Err(off(Source::Flathub));
        }
        let app = self.app(id)?;
        if self.installed().await?.iter().any(|here| here.0 == app.id) {
            return Err(Error::Failed(format!("other: {id} is here already")));
        }
        let fresh = !self.0.app_data.join(&app.id).exists();
        let number = {
            // One lock for both: the install must not start as a plain one.
            let mut trying = lock(&self.0.trying);
            let number = self.enqueue(Kind::Install, &app.id, &app.reference);
            trying.insert(number, fresh);
            number
        };
        self.emit_jobs(conn).await;
        Ok(number)
    }

    /// An app that was tried stays for good. False when it was no trial.
    async fn keep_tried(&self, id: &str, #[zbus(connection)] conn: &Connection) -> Result<bool, Error> {
        self.used();
        let was = self.keep_trial(id, conn).await.map_err(|e| failed(&e))?;
        self.0.trials_moved.notify_one();
        Ok(was)
    }

    /// Apps to install in one go: (set, its apps).
    fn sets(&self) -> Vec<(String, Vec<String>)> {
        let catalogue = self.offered();
        let row = |set: &shelves::Set| {
            let apps: Vec<String> = shelves::members(set, &catalogue).iter().map(|a| a.id.clone()).collect();
            (!apps.is_empty()).then(|| (set.id.to_owned(), apps))
        };
        shelves::SETS.iter().filter_map(row).collect()
    }

    /// Well-known programs without a Linux version that people ask about most: (its name, the closest app).
    fn stand_ins(&self) -> Vec<(String, String)> {
        let catalogue = self.offered();
        let app = |program: &stand_ins::Program| program.apps.iter().find_map(|id| catalogue.get(id));
        stand_ins::often().filter_map(|p| Some((p.name.to_owned(), app(p)?.id.clone()))).collect()
    }

    /// What several apps together bring, with each part they share once: (bytes to download, bytes on disk). Those that
    /// are here count as nothing.
    async fn together(&self, ids: Vec<String>) -> Result<(u64, u64), Error> {
        if !self.is_on(Source::Flathub) {
            return Err(off(Source::Flathub));
        }
        let catalogue = self.offered();
        blocking(move || {
            let found = ids.iter().take(MAX_RESULTS as usize).filter_map(|id| catalogue.get(id));
            flatpak::together(&found.map(|app| app.reference.clone()).collect::<Vec<_>>())
        })
        .await
        .map_err(|e| failed(&e))
    }

    /// The places an app can come from, the first one is the store's pick: source (flathub | system | snap | f-droid), name (what the
    /// distribution calls itself), and what is known without asking anybody: version, download (bytes, with what the
    /// app needs), bytes (on disk), here (this one is installed). The Snap Store is only asked by `SnapOffer`.
    async fn sources(&self, id: &str) -> Result<Vec<Dict>, Error> {
        if self.android().offer(id).is_some() {
            let offered = self.offered_android();
            return Ok(offered.offer(id).map(|offer| android::source(&offered, offer)).into_iter().collect());
        }
        let (app, this) = (self.app(id)?, self.clone());
        blocking(move || {
            let here =
                |source: &str| flatpak::installed().map(|all| all.iter().any(|a| a.0 == app.id && a.4 == source));
            let mut rows = Vec::new();
            let is_here = here(flatpak::REMOTE)?;
            if is_here || this.is_on(Source::Flathub) {
                let mut flathub = Dict::new();
                put(&mut flathub, "source", Source::Flathub.name());
                put(&mut flathub, "version", app.version.as_str());
                put(&mut flathub, "here", is_here);
                rows.push(flathub);
            }
            let one = Catalogue::of(vec![app.clone()]);
            let elsewhere = this.elsewhere(&one);
            let from = |source: Source| elsewhere.iter().find(|e| e.source == source);
            if let Some(distribution) = &this.0.distribution {
                let index = lock(&this.0.shelf).index();
                if let Some(package) = index.package(&app.id) {
                    let mut dict = Dict::new();
                    put(&mut dict, "source", Source::System.name());
                    put(&mut dict, "name", distribution.name.as_str());
                    match (from(Source::System), packages::offer(distribution.manager, package)) {
                        (Some(here), _) => {
                            put(&mut dict, "version", here.version.as_str());
                            put(&mut dict, "bytes", here.bytes);
                            put(&mut dict, "here", true);
                            rows.push(dict);
                        }
                        (None, _) if !this.is_on(Source::System) => {}
                        (None, Ok(offer)) => {
                            put(&mut dict, "version", offer.version);
                            put(&mut dict, "download", offer.download);
                            put(&mut dict, "bytes", offer.installed);
                            rows.push(dict);
                        }
                        // A package that cannot be installed now is no place to get the app from.
                        (None, Err(e)) => log::warn!("{package}: {e:#}"),
                    }
                }
            }
            if snap::is_here() {
                let mut dict = Dict::new();
                put(&mut dict, "source", Source::Snap.name());
                if let Some(here) = from(Source::Snap) {
                    put(&mut dict, "version", here.version.as_str());
                    put(&mut dict, "bytes", here.bytes);
                    put(&mut dict, "here", true);
                }
                rows.push(dict);
            }
            Ok(rows)
        })
        .await
        .map_err(|e| failed(&e))
    }

    /// Asks the Snap Store for the app: version, download, publisher, verified, sandboxed (it is confined). Empty when it
    /// has none.
    async fn snap_offer(&self, id: &str) -> Result<Dict, Error> {
        let app = self.app(id)?;
        let found = blocking(move || snap::find(&app.id)).await.map_err(|e| failed(&e))?;
        let mut dict = Dict::new();
        if let Some(snap) = found {
            put(&mut dict, "version", snap.version);
            put(&mut dict, "download", snap.bytes);
            put(&mut dict, "publisher", snap.publisher);
            put(&mut dict, "verified", snap.verified);
            put(&mut dict, "sandboxed", snap.sandboxed);
        }
        Ok(dict)
    }

    /// Puts an install from one of the `Sources` in line. All but Flathub are for everyone on the computer and ask for the
    /// administrator's password.
    async fn install_from(&self, id: &str, source: &str, #[zbus(connection)] conn: &Connection) -> Result<u32, Error> {
        if source == Source::FDroid.name() {
            return self.install(id, conn).await;
        }
        let source = Source::from_name(source).ok_or_else(|| Error::Failed(format!("gone: no source {source}")))?;
        let number = self.enqueue_from(id, source).await?;
        self.emit_jobs(conn).await;
        Ok(number)
    }

    /// What a downloaded file is, as far as its start tells, at once: the keys of `LookInside` without a plan, an icon and
    /// the store's side.
    async fn look_at(&self, path: &str) -> Result<Dict, Error> {
        self.look_at_file(path).await
    }

    /// Reads a downloaded file whole, without running anything of it, and tells what an install would do here. Seconds for
    /// a large Debian package.
    async fn look_inside(&self, path: &str) -> Result<Dict, Error> {
        self.look_inside_file(path).await
    }

    /// Puts the install of a file that `LookInside` told about in line. `stamp`: of its answer; a file that changed since
    /// is refused. `accepted`: the "accept" of its answer, once the person agreed to that.
    async fn install_file(
        &self,
        path: &str,
        stamp: &str,
        accepted: Vec<String>,
        #[zbus(connection)] conn: &Connection,
    ) -> Result<u32, Error> {
        self.enqueue_file(path, stamp, accepted, conn).await
    }

    /// Starts an `AppImage` from a copy that is deleted when the app is closed. `token`: of the window that asks, so that
    /// the app comes to the front.
    async fn open_once(&self, path: &str, stamp: &str, token: &str) -> Result<(), Error> {
        self.open_file_once(path, stamp, token).await
    }

    /// Puts a removal in line. `delete_data`: also the app's own files (~/.var/app/<id>), for good.
    async fn remove(&self, id: &str, delete_data: bool, #[zbus(connection)] conn: &Connection) -> Result<u32, Error> {
        let jobs = self.take_away(&[id.to_owned()], delete_data, Duration::ZERO, conn).await?;
        jobs.first().copied().ok_or_else(|| Error::NotInstalled(id.to_owned()))
    }

    /// Asks the sources of the installed apps for newer versions: (the apps, how many parts that apps share are old,
    /// bytes to download for those). An app has the keys of `Search`, with "version" the new one where the catalogue
    /// knows it, and: here (the version installed), download, wants (permissions the version here does not have), open
    /// (it runs; an Android app is closed by its update), kept (the person said no to this version), news (what changed,
    /// paragraphs).
    async fn updates(&self) -> Result<(Vec<Dict>, u32, u64), Error> {
        let (catalogue, languages, phone) = (self.catalogue(), self.0.languages.clone(), self.android());
        blocking(move || {
            let notes = updates::Notes::file()?;
            let (found, phone) = std::thread::scope(|scope| {
                let phone = scope.spawn(|| android::updates(&phone));
                (updates::find(&notes, now()), phone.join())
            });
            let phone = phone.unwrap_or_else(|_| Ok(Vec::new())).logged("updates of Android apps").unwrap_or_default();
            let found = match found {
                // One source that does not answer never hides the updates of another.
                Err(e) if !phone.is_empty() => {
                    log::warn!("updates: {e:#}");
                    updates::Found::default()
                }
                found => found?,
            };
            let ids: Vec<&str> = found.apps.iter().map(|u| u.id.as_str()).collect();
            let mut news = catalogue.news(&ids, &languages);
            let mut apps: Vec<Dict> = Vec::new();
            for update in found.apps {
                let mut dict = known(&catalogue, &update.id);
                put(&mut dict, "news", news.remove(&update.id).unwrap_or_default());
                put(&mut dict, "here", update.version);
                put(&mut dict, "download", update.download);
                put(&mut dict, "wants", update.wants);
                put(&mut dict, "open", update.open);
                put(&mut dict, "kept", update.kept);
                apps.push(dict);
            }
            apps.extend(phone);
            Ok((apps, found.shared.0, found.shared.1))
        })
        .await
        .map_err(|e| failed(&e))
    }

    /// The apps that got another version in the last 30 days, the latest first, also when another program updated them:
    /// the keys of `Search`, with "version" the one here, and before (the version before), back (false when there is no
    /// way to it), at (unix seconds), news.
    async fn updated(&self) -> Result<Vec<Dict>, Error> {
        let (catalogue, languages, phone) = (self.catalogue(), self.0.languages.clone(), self.android());
        blocking(move || {
            let phone = android::updated(&phone).logged("updated Android apps").unwrap_or_default();
            let past = updates::past(&updates::Notes::file()?, now())?;
            let ids: Vec<&str> = past.iter().map(|p| p.id.as_str()).collect();
            let mut news = catalogue.news(&ids, &languages);
            let row = |past: updates::Past| {
                let mut dict = known(&catalogue, &past.id);
                put(&mut dict, "news", news.remove(&past.id).unwrap_or_default());
                put(&mut dict, "version", past.version);
                put(&mut dict, "before", past.before);
                put(&mut dict, "at", past.at);
                (past.at, dict)
            };
            let mut rows: Vec<(i64, Dict)> = past.into_iter().map(row).chain(phone).collect();
            rows.sort_by_key(|(at, _)| std::cmp::Reverse(*at));
            Ok(rows.into_iter().map(|(_, dict)| dict).collect())
        })
        .await
        .map_err(|e| failed(&e))
    }

    /// Puts an update in line. A version that was kept back comes too: asking for it is the yes. `accepted`: the `wants`
    /// of `Updates` that the person said yes to; a version that wants more than those fails with "permissions" and
    /// nothing of it is fetched.
    async fn update(
        &self,
        id: &str,
        accepted: Vec<String>,
        #[zbus(connection)] conn: &Connection,
    ) -> Result<u32, Error> {
        self.change(Kind::Update, id, accepted, conn).await
    }

    /// Puts the update of what apps share in line; its job has no app id.
    async fn update_shared(&self, #[zbus(connection)] conn: &Connection) -> u32 {
        let number = self.enqueue(Kind::Shared, "", "");
        self.emit_jobs(conn).await;
        number
    }

    /// Puts the way back to the version before in line. The app then stays there until its source has a newer version
    /// than the one it came from, also for other update tools.
    async fn go_back(&self, id: &str, #[zbus(connection)] conn: &Connection) -> Result<u32, Error> {
        self.change(Kind::Back, id, Vec::new(), conn).await
    }

    /// Says no to the version `Updates` offers of an app, or takes the no back.
    async fn keep(&self, id: &str, keep: bool) -> Result<(), Error> {
        self.used();
        let (id, phone) = (id.to_owned(), self.android());
        blocking(move || {
            if id.starts_with(ANDROID) {
                return android::keep(&phone, &id, keep);
            }
            updates::keep(&id, &updates::Notes::file()?, keep)
        })
        .await
        .map_err(|e| failed(&e))
    }

    /// Puts removals in line that wait `seconds`, at most a minute, before they start: `Cancel` takes one back as if
    /// nothing happened. They go on when the window that asked is closed. The numbers of the jobs, in the order of `ids`.
    async fn remove_soon(
        &self,
        ids: Vec<String>,
        delete_data: bool,
        seconds: u32,
        #[zbus(connection)] conn: &Connection,
    ) -> Result<Vec<u32>, Error> {
        self.take_away(&ids, delete_data, Duration::from_secs(u64::from(seconds.min(60))), conn).await
    }

    /// The apps on this computer by name: the keys of `Search`, with "version" the one here, and mine (installed for
    /// this user), bytes (on disk), permissions (what it may touch now), since (when the store first saw it here), until (when its
    /// day is over, only of an app somebody tries). Of the
    /// distribution's packages and the snaps only apps that the catalogue knows; their "source" is system or snap. The
    /// ones that came from a file have the source file and launch.
    async fn yours(&self) -> Result<Vec<Dict>, Error> {
        let (catalogue, this) = (self.catalogue(), self.clone());
        blocking(move || {
            let tried = Trials::open(&Trials::file()?).all();
            let row = |app: updates::Yours| {
                let mut dict = known(&catalogue, &app.id);
                if catalogue.get(&app.id).is_none() {
                    put(&mut dict, "name", app.name);
                }
                put(&mut dict, "version", app.version);
                put(&mut dict, "mine", app.mine);
                put(&mut dict, "bytes", app.bytes);
                put(&mut dict, "permissions", app.permissions);
                put(&mut dict, "since", app.since);
                if let Some(trial) = tried.iter().find(|t| t.id == app.id) {
                    put(&mut dict, "until", trial.ends);
                }
                dict
            };
            let flathub = updates::yours(&updates::Notes::file()?, now())?;
            let ids: HashSet<String> = flathub.iter().map(|app| app.id.clone()).collect();
            let mut rows: Vec<Dict> = flathub.into_iter().map(row).collect();
            let files = this.yours_from_files();
            let started: HashSet<String> =
                files.iter().filter_map(|dict| <&str>::try_from(dict.get("launch")?).ok()).map(Into::into).collect();
            rows.extend(files);
            let again = |app: &Elsewhere| app.source == Source::System && started.contains(&app.launch);
            for app in this.elsewhere(&catalogue).into_iter().filter(|app| !ids.contains(&app.id) && !again(app)) {
                let mut dict = known(&catalogue, &app.id);
                put(&mut dict, "source", app.source.name());
                put(&mut dict, "version", app.version);
                put(&mut dict, "mine", false);
                put(&mut dict, "bytes", app.bytes);
                put(&mut dict, "permissions", vec![app.permission.to_owned()]);
                put(&mut dict, "since", 0_i64);
                put(&mut dict, "launch", app.launch);
                rows.push(dict);
            }
            let name =
                |dict: &Dict| dict.get("name").and_then(|n| <&str>::try_from(n).ok()).unwrap_or("").to_lowercase();
            rows.sort_by_cached_key(name);
            Ok(rows)
        })
        .await
        .map_err(|e| failed(&e))
    }

    /// Bytes that the apps' own files (~/.var/app/<id>) take, in the order of `ids`.
    async fn own_files(&self, ids: Vec<String>) -> Result<Vec<u64>, Error> {
        self.used();
        let apps = self.0.app_data.clone();
        blocking(move || {
            let android = from_file::own_files(&ids);
            let bytes = |id: &String| android.get(id).copied().unwrap_or_else(|| data::size(&apps, id));
            Ok(ids.iter().map(bytes).collect())
        })
        .await
        .map_err(|e| failed(&e))
    }

    /// Takes a waiting job out of the line or stops the running one. A job that ended stays as it is. A running change of
    /// the distribution's packages cannot be stopped: "Failed", and it goes on.
    async fn cancel(&self, job: u32, #[zbus(connection)] conn: &Connection) -> Result<(), Error> {
        self.used();
        {
            let cancel = lock(&self.0.cancel);
            let found = lock(&self.0.queue).cancel(job);
            match found {
                Cancel::Stop => cancel.cancel(),
                Cancel::Dropped => drop(lock(&self.0.installing).remove(&job)),
                Cancel::Refused => {
                    return Err(Error::Failed("other: this change cannot be stopped any more".into()));
                }
                Cancel::Nothing => {}
            }
        }
        self.emit_jobs(conn).await;
        Ok(())
    }

    /// Forgets the jobs that ended.
    async fn clear_ended(&self, #[zbus(connection)] conn: &Connection) {
        lock(&self.0.queue).clear();
        self.emit_jobs(conn).await;
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn refusals_made_at_once_all_stay() -> anyhow::Result<()> {
        let tmp = tempfile::tempdir()?;
        let writing = Mutex::default();
        let words = [
            "devices:all",
            "files:home",
            "network",
            "sockets:pulseaudio",
            "sockets:x11",
            "talk:org.freedesktop.secrets",
        ];
        for round in 0..50 {
            let id = format!("org.a.A{round}");
            std::thread::scope(|scope| {
                let calls = words.map(|word| scope.spawn(|| change_access(&writing, tmp.path(), &id, word, true)));
                calls.into_iter().try_for_each(|call| call.join().expect("no panic"))
            })?;
            let mut taken = access::refused(tmp.path(), &id)?;
            taken.sort();
            assert_eq!(taken, words, "round {round}");
        }
        Ok(())
    }
}
