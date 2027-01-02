//! What the service does with F-Droid's Android apps: finds them beside the others, tells what they are, and has
//! droiduin install them.

use std::collections::HashMap;

use super::{Arc, Connection, Dict, Duration, FRESH, Source, Store, blocking, lock, metered, now, put};

use anyhow::{Context, ensure};

use crate::android::{Runner, Signed};
use crate::catalogue::App;
use crate::fdroid::{Apps, Offer};
use crate::flatpak::Failure;
use crate::queue::ANDROID;
use crate::updates::{self, Notes};

/// The keys of `Search` of one of F-Droid's apps, and: fits ("" it runs here, "phone" only with droiduin's part for a
/// phone's code), icon-address (where its icon is, for `Picture`), warnings (F-Droid's words, as "Tracking"). `None` for
/// every other app.
pub(super) fn describe(apps: &Apps, app: &App) -> Option<Dict> {
    let offer = apps.offer(&app.id)?;
    let mut dict = super::describe(app, None);
    put(&mut dict, "source", Source::FDroid.name());
    put(&mut dict, "fits", if offer.phone_only { "phone" } else { "" });
    put(&mut dict, "icon-address", apps.icon(&app.id));
    put(&mut dict, "warnings", offer.warnings.clone());
    Some(dict)
}

/// Its row of `Sources`.
pub(super) fn source(offer: &Offer) -> Dict {
    let mut dict = Dict::new();
    put(&mut dict, "source", Source::FDroid.name());
    put(&mut dict, "version", offer.version.as_str());
    put(&mut dict, "download", offer.file.size);
    dict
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
        let offer = apps.offer(&id).filter(|offer| offer.updates(app))?;
        let mut dict = describe(apps, apps.catalogue.get(&id)?)?;
        let news = apps.details(&id).map(|details| paragraphs(&details.news)).unwrap_or_default();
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
        let mut dict = apps.catalogue.get(&past.id).and_then(|app| describe(apps, app));
        let dict = dict.get_or_insert_with(|| {
            let name = past.id.trim_start_matches(ANDROID).to_owned();
            super::describe(&App { id: past.id.clone(), name, ..App::default() }, None)
        });
        // F-Droid's news are of its newest version, which the one here may not be.
        let newest = apps.offer(&past.id).is_some_and(|offer| offer.version == past.version);
        let news = apps.details(&past.id).ok().filter(|_| newest).map(|details| paragraphs(&details.news));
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
        apps.offer(id).with_context(|| format!("there is no update of {id}"))?.code.to_string()
    } else {
        String::new()
    };
    here.notes.answer(id, &code)
}

/// Whether F-Droid has a newer version for the app here. Blocking.
pub(super) fn has_update(apps: &Apps, id: &str) -> bool {
    let signed = Runner::find().and_then(|runner| runner.signed().ok()).unwrap_or_default();
    apps.offer(id).is_some_and(|offer| signed.iter().any(|here| offer.updates(here)))
}

impl Store {
    pub(super) fn android(&self) -> Arc<Apps> {
        self.used();
        lock(&self.0.stock).android.clone()
    }

    /// Blocking.
    pub(super) fn android_page(&self, id: &str) -> anyhow::Result<Dict> {
        let apps = self.android();
        let dict = apps.catalogue.get(id).and_then(|app| describe(&apps, app));
        let mut dict = dict.with_context(|| format!("F-Droid has no {id}"))?;
        let details = apps.details(id)?;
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
            this.0.fdroid.tidy();
            if Runner::find().is_none() { Ok(None) } else { this.0.fdroid.load() }
        });
        match found.await {
            Ok(Some(apps)) => self.stock_android(apps),
            Ok(None) => {}
            Err(e) => log::warn!("{e:#}"),
        }
    }

    fn stock_android(&self, apps: Apps) {
        log::info!("{} apps of F-Droid", apps.catalogue.apps.len());
        lock(&self.0.stock).android = Arc::new(apps);
    }

    pub(super) async fn keep_fdroid_fresh(&self, conn: &Connection) {
        let age = self.0.fdroid.age();
        if age.is_some_and(|age| age < Duration::from_secs(FRESH.unsigned_abs())) && !self.no_android() {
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
        match blocking(move || this.0.fdroid.refresh()).await {
            Ok(apps) => {
                self.stock_android(apps);
                log::info!("F-Droid answered in {} s", now() - begun);
            }
            Err(e) => log::warn!("F-Droid: {e:#}"),
        }
        lock(&self.0.stock).android_busy = false;
        self.used();
        self.emit_catalogue(conn).await;
    }

    /// Fetches the app and hands it to droiduin. Blocking. It stops while it fetches; an app is either whole or not here.
    pub(super) fn install_android(
        &self,
        id: &str,
        stopped: impl Fn() -> bool,
        progress: impl Fn(u64, u64),
    ) -> anyhow::Result<()> {
        let runner = Runner::find().ok_or_else(|| Failure::error("runner", "no droiduin"))?;
        let offer = lock(&self.0.stock).android.offer(id).cloned();
        let offer = offer.ok_or_else(|| Failure::error("gone", format!("F-Droid has no {id} for this computer")))?;
        let room = self.0.fdroid.room()?;
        let file = self.0.fdroid.download(&offer, room.path(), &stopped, progress)?;
        let about = runner.inspect(&file, false, &room.path().join("icon.png"))?;
        ensure!(about.package == offer.package && about.code == offer.code, "{id}: the file is another app's");
        if !about.questions().is_empty() {
            return Err(Failure::error("conflict", format!("{id}: the one here is signed by somebody else")));
        }
        ensure!(!stopped(), "stopped");
        runner.install(&file, false, &[])
    }
}
