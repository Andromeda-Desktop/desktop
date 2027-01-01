//! What the service does with F-Droid's Android apps: finds them beside the others, tells what they are, and has
//! droiduin install them.

use super::{Arc, Connection, Dict, Duration, FRESH, Source, Store, blocking, lock, metered, now, put};

use anyhow::{Context, ensure};

use crate::android::Runner;
use crate::catalogue::App;
use crate::fdroid::{Apps, Offer};
use crate::flatpak::Failure;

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
