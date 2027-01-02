//! What the service does with F-Droid's Android apps: finds them beside the others, tells what they are, and has
//! droiduin install them.

use std::collections::HashMap;

use super::{Arc, Connection, Dict, Duration, FRESH, Source, Store, blocking, lock, metered, now, put};

use anyhow::{Context, ensure};

use crate::android::{Runner, Signed};
use crate::catalogue::App;
use crate::fdroid::{Added, Apps, Listed, Offer, Repository};
use crate::flatpak::Failure;
use crate::queue::ANDROID;
use crate::updates::{self, Notes};

/// The keys of `Search` of one of F-Droid's apps, and: fits ("" it runs here, "phone" only with droiduin's part for a
/// phone's code), icon-address (where its icon is, for `Picture`), warnings (F-Droid's words, as "Tracking"). `None` for
/// every other app.
pub(super) fn describe(apps: &Apps, app: &App) -> Option<Dict> {
    Some(describe_as(apps, app, apps.first(&app.id)?))
}

/// The same for the one that `listed` is.
fn describe_as(apps: &Apps, app: &App, listed: &Listed) -> Dict {
    let offer = &listed.offer;
    let mut dict = super::describe(app, None);
    put(&mut dict, "source", Source::FDroid.name());
    put(&mut dict, "fits", if offer.phone_only { "phone" } else { "" });
    put(&mut dict, "icon-address", listed.icon.as_str());
    put(&mut dict, "warnings", offer.warnings.clone());
    put(&mut dict, "catalogue", apps.named(&offer.from));
    dict
}

/// Its row of `Sources`.
pub(super) fn source(apps: &Apps, offer: &Offer) -> Dict {
    let mut dict = Dict::new();
    put(&mut dict, "source", Source::FDroid.name());
    put(&mut dict, "version", offer.version.as_str());
    put(&mut dict, "download", offer.file.size);
    put(&mut dict, "catalogue", apps.named(&offer.from));
    dict
}

/// Whether Android apps run on this computer.
pub(super) fn runs() -> bool {
    Runner::find().is_some()
}

/// What the Android apps here are, and what is noted of them.
struct Here {
    signed: Vec<Signed>,
    versions: HashMap<String, String>,
    notes: Notes,
}

impl Here {
    /// `None` without droiduin, or with one that does not answer: what is noted then stays as it is. Blocking.
    fn look() -> anyhow::Result<Option<Self>> {
        let Some(runner) = Runner::find() else { return Ok(None) };
        let (signed, versions) = match runner.signed().and_then(|signed| Ok((signed, runner.versions()?))) {
            Ok(said) => said,
            Err(e) => {
                log::warn!("{e:#}");
                return Ok(None);
            }
        };
        let row = |app: &Signed| {
            let version = versions.get(&app.package).cloned().unwrap_or_default();
            (format!("{ANDROID}{}", app.package), app.code.to_string(), version)
        };
        let rows: Vec<_> = signed.iter().map(row).collect();
        let notes = updates::android(&Notes::file()?, &rows, now())?;
        Ok(Some(Self { signed, versions, notes }))
    }
}

impl Here {
    fn app(&self, id: &str) -> Option<&Signed> {
        self.signed.iter().find(|app| id.strip_prefix(ANDROID) == Some(app.package.as_str()))
    }
}

/// The icon on disk of an app that is here.
fn put_icon(dict: &mut Dict, package: &str) {
    if let Some(icon) = crate::android::icon(package) {
        put(dict, "icon", icon.to_string_lossy().into_owned());
    }
}

fn paragraphs(text: &str) -> Vec<String> {
    text.lines().map(str::trim).filter(|line| !line.is_empty()).map(str::to_owned).collect()
}

/// The rows of `Updates` for the apps here that F-Droid has a newer version of. Blocking.
pub(super) fn updates(apps: &Apps) -> anyhow::Result<Vec<Dict>> {
    let Some(here) = Here::look()? else { return Ok(Vec::new()) };
    let row = |app: &Signed| {
        let id = format!("{ANDROID}{}", app.package);
        let listed = apps.over(&id, Some(app)).filter(|listed| listed.offer.updates(app))?;
        let offer = &listed.offer;
        let mut dict = describe_as(apps, apps.catalogue.get(&id)?, listed);
        let news = apps.details(listed).map(|details| paragraphs(&details.news)).unwrap_or_default();
        put(&mut dict, "version", offer.version.as_str());
        put_icon(&mut dict, &app.package);
        put(&mut dict, "news", news);
        put(&mut dict, "here", here.versions.get(&app.package).cloned().unwrap_or_default());
        put(&mut dict, "download", offer.file.size);
        put(&mut dict, "wants", Vec::<String>::new());
        put(&mut dict, "open", app.running);
        put(&mut dict, "kept", here.notes.kept(&id, &offer.code.to_string()));
        Some(dict)
    };
    Ok(here.signed.iter().filter_map(row).collect())
}

/// The rows of `Updated`: (when, the row). There is no way back: Android takes no older version. Blocking.
pub(super) fn updated(apps: &Apps) -> anyhow::Result<Vec<(i64, Dict)>> {
    let Some(here) = Here::look()? else { return Ok(Vec::new()) };
    let row = |past: updates::Past| {
        let listed = apps.over(&past.id, here.app(&past.id));
        let mut dict = apps.catalogue.get(&past.id).zip(listed).map(|(app, listed)| describe_as(apps, app, listed));
        let dict = dict.get_or_insert_with(|| {
            let name = past.id.trim_start_matches(ANDROID).to_owned();
            super::describe(&App { id: past.id.clone(), name, ..App::default() }, None)
        });
        // A catalogue's news are of its newest version, which the one here may not be.
        let newest = listed.filter(|listed| listed.offer.version == past.version);
        let news = newest.and_then(|listed| apps.details(listed).ok()).map(|details| paragraphs(&details.news));
        put(dict, "news", news.unwrap_or_default());
        put(dict, "version", past.version);
        put_icon(dict, past.id.trim_start_matches(ANDROID));
        put(dict, "before", "");
        put(dict, "back", false);
        put(dict, "at", past.at);
        (past.at, std::mem::take(dict))
    };
    Ok(here.notes.past(now()).into_iter().map(row).collect())
}

/// Says no to the version F-Droid has of the app, or takes the no back. Blocking.
pub(super) fn keep(apps: &Apps, id: &str, keep: bool) -> anyhow::Result<()> {
    let here = Here::look()?.context("droiduin does not answer")?;
    let code = if keep {
        let listed = apps.over(id, here.app(id)).with_context(|| format!("there is no update of {id}"))?;
        listed.offer.code.to_string()
    } else {
        String::new()
    };
    here.notes.answer(id, &code)
}

/// Whether F-Droid has a newer version for the app here. Blocking.
pub(super) fn has_update(apps: &Apps, id: &str) -> bool {
    let signed = Runner::find().and_then(|runner| runner.signed().ok()).unwrap_or_default();
    signed.iter().any(|here| apps.over(id, Some(here)).is_some_and(|listed| listed.offer.updates(here)))
}

impl Store {
    pub(super) fn android(&self) -> Arc<Apps> {
        self.used();
        lock(&self.0.stock).android.clone()
    }

    /// Those of the catalogues that are on.
    pub(super) fn offered_android(&self) -> Arc<Apps> {
        self.used();
        lock(&self.0.stock).offered_android.clone()
    }

    /// The list to read `id` from: what is on offer, else everything, for an app that is here.
    pub(super) fn android_with(&self, id: &str) -> Arc<Apps> {
        let offered = self.offered_android();
        if offered.offer(id).is_some() { offered } else { self.android() }
    }

    /// Blocking.
    pub(super) fn android_page(&self, id: &str) -> anyhow::Result<Dict> {
        let apps = self.android_with(id);
        let dict = apps.catalogue.get(id).and_then(|app| describe(&apps, app));
        let mut dict = dict.with_context(|| format!("F-Droid has no {id}"))?;
        let details = apps.details(apps.first(id).context("no longer listed")?)?;
        let links = details.links.into_iter().map(|(kind, url)| (kind.to_owned(), url)).collect::<Vec<_>>();
        put(&mut dict, "description", details.description);
        put(&mut dict, "release-notes", details.news);
        put(&mut dict, "screenshots", details.pictures);
        put(&mut dict, "links", links);
        Ok(dict)
    }

    /// Reads F-Droid's catalogue on disk. Before the name is taken, as `load`.
    pub async fn load_fdroid(&self) {
        let this = self.clone();
        let found = blocking(move || {
            if Runner::find().is_some() {
                this.repositories().iter().for_each(Repository::tidy);
                this.stock_android();
            }
            Ok(())
        });
        if let Err(e) = found.await {
            log::warn!("{e:#}");
        }
    }

    /// F-Droid's and the user's own. Blocking.
    fn repositories(&self) -> Vec<Repository> {
        let (cache, languages) = (crate::pictures::folder(), &self.0.languages);
        let own = Added::all().unwrap_or_else(|e| {
            log::warn!("{e:#}");
            Vec::new()
        });
        let own = own.iter().map(|added| Repository::added(&cache, languages, added));
        std::iter::once(Repository::new(&cache, languages)).chain(own).collect()
    }

    /// Takes what is on disk. Blocking.
    fn stock_android(&self) {
        let _one = lock(&self.0.stocking);
        let found = self.repositories().into_iter().filter_map(|catalogue| {
            catalogue.load().unwrap_or_else(|e| {
                log::warn!("{}: {e:#}", catalogue.address());
                None
            })
        });
        let apps = found.reduce(Apps::join).unwrap_or_default();
        log::info!("{} Android apps of {} catalogues", apps.catalogue.apps.len(), apps.from.len());
        lock(&self.0.stock).android = Arc::new(apps);
        self.sort_out();
    }

    pub(super) async fn keep_fdroid_fresh(&self, conn: &Connection) {
        let this = self.clone();
        let fresh = blocking(move || {
            let fresh = |age: Duration| age < Duration::from_secs(FRESH.unsigned_abs());
            Ok(this.repositories().iter().all(|catalogue| catalogue.age().is_some_and(fresh)))
        });
        if fresh.await.unwrap_or(false) && !self.no_android() {
            return;
        }
        if metered().await {
            log::info!("F-Droid's catalogue is old; not fetched on a metered network");
            return;
        }
        self.fetch_fdroid(conn).await;
    }

    fn no_android(&self) -> bool {
        lock(&self.0.stock).android.catalogue.apps.is_empty()
    }

    /// Asks F-Droid for a newer catalogue, unless that already runs or nothing here runs its apps.
    pub(super) async fn fetch_fdroid(&self, conn: &Connection) {
        if Runner::find().is_none() || std::mem::replace(&mut lock(&self.0.stock).android_busy, true) {
            return;
        }
        let begun = now();
        let this = self.clone();
        let asked = blocking(move || {
            for catalogue in this.repositories() {
                match catalogue.refresh() {
                    Ok(_) => log::info!("{} answered by {} s", catalogue.address(), now() - begun),
                    Err(e) => log::warn!("{}: {e:#}", catalogue.address()),
                }
            }
            this.stock_android();
            Ok(())
        });
        if let Err(e) = asked.await {
            log::warn!("{e:#}");
        }
        lock(&self.0.stock).android_busy = false;
        self.used();
        self.emit_catalogue(conn).await;
    }

    /// The rows of `Catalogues`.
    pub(super) fn catalogue_rows(&self) -> Vec<Dict> {
        let apps = self.android();
        let row = |catalogue: &Repository| {
            let found = apps.from.iter().find(|(from, ..)| from == catalogue.address());
            let count = found.map_or(0, |(.., count)| *count);
            let known = found.map(|(_, name, _)| name.as_str()).filter(|name| !name.is_empty());
            let name = known.unwrap_or_else(|| if catalogue.is_fdroid() { "F-Droid" } else { catalogue.address() });
            let mut dict = Dict::new();
            put(&mut dict, "address", catalogue.address());
            put(&mut dict, "name", name);
            put(&mut dict, "apps", u32::try_from(count).unwrap_or(u32::MAX));
            put(&mut dict, "own", !catalogue.is_fdroid());
            dict
        };
        self.repositories().iter().map(row).collect()
    }

    /// Takes the catalogue at `link` in once it answered, signed as the link says. Blocking.
    pub(super) fn take_in(&self, link: &str) -> anyhow::Result<()> {
        ensure!(Runner::find().is_some(), Failure::error("runner", "no droiduin"));
        let added = Added::parse(link)?;
        let new = Repository::added(&crate::pictures::folder(), &self.0.languages, &added);
        if self.repositories().iter().any(|one| one.address() == new.address()) {
            return Err(Failure::error("known", format!("{} is there already", new.address())));
        }
        if let Err(e) = new.refresh() {
            new.forget();
            return Err(e);
        }
        {
            let _one = lock(&self.0.cataloguing);
            let mut all = Added::all()?;
            if all.iter().all(|one| one.address != added.address) {
                all.push(added);
                Added::keep(&all)?;
            }
        }
        self.stock_android();
        Ok(())
    }

    /// The apps from there stay, without updates. Blocking.
    pub(super) fn give_up(&self, address: &str) -> anyhow::Result<()> {
        {
            let _one = lock(&self.0.cataloguing);
            let mut all = Added::all()?;
            let at = all.iter().position(|one| one.address == address);
            let at = at.ok_or_else(|| Failure::error("gone", format!("{address} is no catalogue of yours")))?;
            let gone = all.remove(at);
            Added::keep(&all)?;
            Repository::added(&crate::pictures::folder(), &self.0.languages, &gone).forget();
        }
        self.stock_android();
        Ok(())
    }

    /// Fetches the app and hands it to droiduin. Blocking. It stops while it fetches; an app is either whole or not here.
    pub(super) fn install_android(
        &self,
        id: &str,
        stopped: impl Fn() -> bool,
        progress: impl Fn(u64, u64),
    ) -> anyhow::Result<()> {
        let runner = Runner::find().ok_or_else(|| Failure::error("runner", "no droiduin"))?;
        let here = runner.signed()?.into_iter().find(|app| id.strip_prefix(ANDROID) == Some(app.package.as_str()));
        // An update comes from any catalogue, and an install in line goes on when its place is turned off.
        let apps = if here.is_some() { self.android() } else { self.android_with(id) };
        let offer = apps.over(id, here.as_ref()).map(|listed| listed.offer.clone());
        let offer = offer.ok_or_else(|| Failure::error("gone", format!("F-Droid has no {id} for this computer")))?;
        let from = self.repositories().into_iter().find(|catalogue| catalogue.address() == offer.from);
        let from = from.ok_or_else(|| Failure::error("gone", format!("{} is no catalogue any more", offer.from)))?;
        let room = from.room()?;
        let file = from.download(&offer, room.path(), &stopped, progress)?;
        let about = runner.inspect(&file, false, &room.path().join("icon.png"))?;
        ensure!(about.package == offer.package && about.code == offer.code, "{id}: the file is another app's");
        if !about.questions().is_empty() {
            return Err(Failure::error("conflict", format!("{id}: the one here is signed by somebody else")));
        }
        ensure!(!stopped(), "stopped");
        runner.install(&file, false, &[])
    }
}
