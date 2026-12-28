//! What the service does with a downloaded `AppImage`, Debian package or Android app: tells what it is, installs it in the
//! same line as every other app, opens it once, and finds it again among the apps that are here.

use super::{
    Cancellable, CancellableExt, Catalogue, Connection, Dict, Error, Job, Kind, Logged, Path, PathBuf, Source, State,
    Store, blocking, catalogue, failed, flatpak, lock, now, put,
};
use std::collections::HashMap;

use crate::android::{Runner, Signature};
use crate::app_files::{self, Seen};
use crate::appimages::{self, Place};
use crate::debs::{self, Plan};
use crate::packages::{self, Distribution, Manager};
use crate::queue::ANDROID;

use andromeda_app_file::Kind as FileKind;

/// The ids of apps that came from a file. No other app has a "/" in its id.
const APPIMAGE: &str = "appimage/";
const DEB: &str = "deb/";

fn kind_name(kind: FileKind) -> &'static str {
    match kind {
        FileKind::Deb => "deb",
        FileKind::AppImage => "appimage",
        FileKind::Apk => "apk",
        FileKind::Page => "page",
        FileKind::Empty => "empty",
        FileKind::Other => "other",
    }
}

/// The file's own words, with its name where it does not tell one.
fn describe(seen: &Seen, distribution: Option<&Distribution>) -> Dict {
    let look = &seen.look;
    let (mut name, version) = app_files::from_name(&seen.path);
    if look.kind == FileKind::Deb && !look.package.is_empty() {
        name = app_files::title(&look.package);
    }
    let given = |own: &str, other: String| if own.is_empty() { other } else { own.to_owned() };
    let origin = app_files::origin(&seen.path).unwrap_or_default();
    let mut dict = Dict::new();
    put(&mut dict, "kind", kind_name(look.kind));
    put(&mut dict, "size", look.size);
    put(&mut dict, "whole", look.whole);
    put(&mut dict, "cut", look.cut);
    put(&mut dict, "name", given(&look.name, name));
    put(&mut dict, "summary", look.summary.as_str());
    put(&mut dict, "version", given(&look.version, version));
    put(&mut dict, "maker", look.maker.as_str());
    put(&mut dict, "package", look.package.as_str());
    put(&mut dict, "homepage", look.homepage.as_str());
    put(&mut dict, "icon", seen.icon.to_string_lossy().into_owned());
    put(&mut dict, "no-app", look.no_app);
    put(&mut dict, "updates", look.updates);
    put(&mut dict, "host", app_files::host(&origin).unwrap_or_default());
    put(&mut dict, "page", origin.as_str());
    put(&mut dict, "system", distribution.map_or("", |d| d.name.as_str()));
    put(&mut dict, "stamp", seen.stamp.text());
    dict
}

fn fits(seen: &Seen, distribution: Option<&Distribution>) -> &'static str {
    match seen.look.kind {
        FileKind::Deb => debs::fits(&seen.look, distribution.is_some_and(|d| d.manager == Manager::Apt)),
        FileKind::AppImage if !["", app_files::architecture()].contains(&seen.look.architecture.as_str()) => {
            "architecture"
        }
        FileKind::Apk => match &seen.android {
            Some(found) => found.fits(),
            None if Runner::find().is_none() => "runner",
            None => "",
        },
        _ => "",
    }
}

fn relation(order: i32) -> &'static str {
    match order {
        0 => "same",
        1.. => "newer",
        _ => "older",
    }
}

fn order(a: &str, b: &str) -> Option<i32> {
    app_files::compare(a, b).map(|order| order as i32)
}

impl Store {
    /// Waits for the whole file. Blocking.
    fn look_inside_now(&self, path: &Path, catalogue: &Catalogue) -> anyhow::Result<Dict> {
        let (first, looking) = app_files::look(path, &self.0.languages)?;
        log::info!("{}: {}", path.display(), kind_name(first.kind));
        let distribution = self.0.distribution.as_ref();
        let apt = distribution.is_some_and(|d| d.manager == Manager::Apt);
        let package = first.kind == FileKind::Deb && !first.cut && debs::fits(&first, apt).is_empty();
        // apt needs as long for its answer as the file takes to read.
        let (seen, plan) = std::thread::scope(|scope| {
            let plan = package.then(|| scope.spawn(|| debs::plan(path, &first.package)));
            let seen = looking.rest(&app_files::icons());
            (seen, plan.and_then(|plan| plan.join().ok()))
        });
        let mut seen = seen?;
        Self::ask_runner(&mut seen)?;
        let mut dict = describe(&seen, distribution);
        let look = &seen.look;
        let app = is_app(&seen);
        if app {
            let fits = fits(&seen, distribution);
            put(&mut dict, "fits", fits);
            if look.kind == FileKind::Deb && fits.is_empty() {
                self.describe_plan(&mut dict, &seen, plan.unwrap_or_else(|| debs::plan(path, &look.package))?);
            }
            if look.kind == FileKind::AppImage {
                let name = if look.name.is_empty() { app_files::from_name(path).0 } else { look.name.clone() };
                if let Some(here) = Place::get()?.version_of(look, &name) {
                    put(&mut dict, "here", here.version.as_str());
                    put(&mut dict, "here-id", format!("{APPIMAGE}{}", here.key));
                    put(&mut dict, "here-launch", here.launch);
                    put(&mut dict, "relation", order(&look.version, &here.version).map_or("", relation));
                }
            }
            describe_android(&mut dict, &seen);
        }
        if app && !look.no_app {
            Self::describe_same(&mut dict, &seen, catalogue)?;
        }
        lock(&self.0.files).put(seen);
        Ok(dict)
    }

    /// What only droiduin can tell of an Android app.
    fn ask_runner(seen: &mut Seen) -> anyhow::Result<()> {
        if seen.look.kind != FileKind::Apk || seen.look.cut {
            return Ok(());
        }
        if let Some(runner) = Runner::find() {
            return app_files::ask_runner(seen, &runner, &app_files::icons());
        }
        // So that the store can still know the app.
        seen.look.name = app_files::from_name(&seen.path).0;
        Ok(())
    }

    /// What apt says to the package.
    fn describe_plan(&self, dict: &mut Dict, seen: &Seen, plan: Plan) {
        let names = |packages: &[String]| -> Vec<String> {
            packages.iter().map(|package| debs::app_name(package, &self.0.languages)).collect()
        };
        put(dict, "accept", debs::questions(&plan));
        put(dict, "adds", plan.adds);
        put(dict, "renews", plan.renews);
        put(dict, "removes", names(&plan.removes));
        put(dict, "missing", plan.missing);
        put(dict, "download", plan.download);
        if !plan.here.is_empty() {
            put(dict, "here", plan.here.as_str());
            put(dict, "relation", relation(debs::compare(&seen.look.version, &plan.here)));
            put(dict, "here-launch", debs::launch(&seen.look.package));
            let from_file = debs::installed(&self.0.languages).iter().any(|app| app.package == seen.look.package);
            put(dict, "here-id", if from_file { format!("{DEB}{}", seen.look.package) } else { String::new() });
        }
    }

    /// The same app in the store, and whether the store's version is newer than the file's.
    fn describe_same(dict: &mut Dict, seen: &Seen, catalogue: &Catalogue) -> anyhow::Result<()> {
        let origin = app_files::origin(&seen.path);
        let Some(app) = app_files::same_app(catalogue, &seen.look, origin.as_deref()) else { return Ok(()) };
        // A package's version has parts that only its distribution counts: "1:1.4.0-2".
        let version = seen.look.version.split_once(':').map_or(seen.look.version.as_str(), |(_, rest)| rest);
        put(dict, "store", app.id.as_str());
        put(dict, "store-version", app.version.as_str());
        // A phone's version of an app counts by itself.
        let counted = if seen.look.kind == FileKind::Apk { None } else { order(&app.version, version) };
        put(dict, "store-relation", counted.map_or("", relation));
        if seen.look.summary.is_empty() {
            put(dict, "summary", app.summary.as_str());
        }
        put(dict, "store-here", flatpak::installed()?.iter().any(|here| here.0 == app.id));
        // A picture of the store's own for a file without one.
        if seen.icon.as_os_str().is_empty()
            && let Some(icon) = catalogue::icon(catalogue.dir(), &app.id)
        {
            put(dict, "icon", icon.to_string_lossy().into_owned());
        }
        Ok(())
    }

    pub(super) async fn look_inside_file(&self, path: &str) -> Result<Dict, Error> {
        let (this, catalogue, path) = (self.clone(), self.catalogue(), absolute(path)?);
        let answer = blocking(move || this.look_inside_now(&path, &catalogue)).await;
        self.used();
        answer.map_err(|e| failed(&e))
    }

    pub(super) async fn look_at_file(&self, path: &str) -> Result<Dict, Error> {
        self.used();
        let (this, path) = (self.clone(), absolute(path)?);
        blocking(move || {
            let (look, looking) = app_files::look(&path, &this.0.languages)?;
            let seen = looking.only(look);
            let distribution = this.0.distribution.as_ref();
            let mut dict = describe(&seen, distribution);
            put(&mut dict, "fits", fits(&seen, distribution));
            Ok(dict)
        })
        .await
        .map_err(|e| failed(&e))
    }

    /// The file as the person saw it; one that was exchanged since is refused.
    fn seen(&self, path: &Path, stamp: &str) -> anyhow::Result<Seen> {
        let known = lock(&self.0.files).get(path).cloned();
        let seen = if let Some(seen) = known {
            seen
        } else {
            // The service was started again since.
            let mut seen = app_files::look(path, &self.0.languages)?.1.rest(&app_files::icons())?;
            Self::ask_runner(&mut seen)?;
            seen
        };
        seen.open()?;
        if seen.stamp.text() != stamp {
            return Err(flatpak::Failure::error("changed", format!("{} changed", path.display())));
        }
        Ok(seen)
    }

    async fn fitting(&self, path: &str, stamp: &str) -> Result<Seen, Error> {
        self.used();
        let (this, path, stamp) = (self.clone(), absolute(path)?, stamp.to_owned());
        blocking(move || {
            let seen = this.seen(&path, &stamp)?;
            let why = if is_app(&seen) { fits(&seen, this.0.distribution.as_ref()) } else { "broken" };
            if why.is_empty() { Ok(seen) } else { Err(flatpak::Failure::error(why_word(why), why)) }
        })
        .await
        .map_err(|e| failed(&e))
    }

    pub(super) async fn enqueue_file(
        &self,
        path: &str,
        stamp: &str,
        accepted: Vec<String>,
        conn: &Connection,
    ) -> Result<u32, Error> {
        let seen = self.fitting(path, stamp).await?;
        let id = match seen.look.kind {
            FileKind::Deb => format!("{DEB}{}", seen.look.package),
            FileKind::Apk => format!("{ANDROID}{}", seen.look.package),
            _ => format!("{APPIMAGE}{}", appimages::key_of(&seen)),
        };
        let number = {
            // One lock for both: the job must not start without its file.
            let mut waiting = lock(&self.0.installing);
            let mut queue = lock(&self.0.queue);
            let number = queue.add_from(Source::File, Kind::Install, &id, path);
            queue.accept(number, accepted);
            waiting.insert(number, seen);
            number
        };
        self.0.added.notify_one();
        self.emit_jobs(conn).await;
        Ok(number)
    }

    pub(super) async fn open_file_once(&self, path: &str, stamp: &str, token: &str) -> Result<(), Error> {
        let seen = self.fitting(path, stamp).await?;
        if seen.look.kind != FileKind::AppImage {
            return Err(Error::Failed("other: only an AppImage opens without an install".to_owned()));
        }
        let names = ["XDG_ACTIVATION_TOKEN", "DESKTOP_STARTUP_ID"];
        let environment = names.map(|name| (name.to_owned(), token.to_owned())).to_vec();
        let environment = if token.is_empty() { Vec::new() } else { environment };
        blocking(move || Place::get()?.open_once(&seen, &environment)).await.map_err(|e| failed(&e))
    }

    /// Runs an install from a file, or the removal of what came from one.
    pub(super) async fn run_file(
        &self,
        job: &Job,
        cancel: Cancellable,
        progress: impl Fn(u64, u64) + Send + 'static,
    ) -> State {
        let seen = lock(&self.0.installing).remove(&job.number);
        if let Some(package) = job.app.strip_prefix(DEB) {
            if job.kind != Kind::Install {
                return packages::remove_file(package).await;
            }
            let Some(seen) = seen else { return State::Failed("gone", "no file".to_owned()) };
            return packages::install_file(&seen, &job.accepted, &cancel, progress).await;
        }
        let android = job.app.strip_prefix(ANDROID).map(|package| (package.to_owned(), job.accepted.clone()));
        let key = job.app.strip_prefix(APPIMAGE).unwrap_or_default().to_owned();
        let (this, number, kind, stop) = (self.clone(), job.number, job.kind, cancel.clone());
        let done = blocking(move || {
            if let Some((package, accepted)) = android {
                return change_android(kind, &package, seen.as_ref(), &accepted);
            }
            let place = Place::get()?;
            if kind != Kind::Install {
                return place.remove(&key);
            }
            let seen = seen.ok_or_else(|| flatpak::Failure::error("gone", "no file"))?;
            let app = place.install(&seen, &stop, &progress, now())?;
            // Some files tell their name only once they are unpacked.
            lock(&this.0.queue).rename(number, &format!("{APPIMAGE}{}", app.key));
            Ok(())
        });
        match done.await {
            Ok(()) => State::Done,
            Err(_) if cancel.is_cancelled() => State::Cancelled,
            Err(e) => {
                log::warn!("{}: {e:#}", job.app);
                State::Failed(flatpak::reason(&e), format!("{e:#}"))
            }
        }
    }

    /// The apps here that came from a file, with the keys of `Yours`. Blocking.
    pub(super) fn yours_from_files(&self) -> Vec<Dict> {
        let row = |id: String, name: String, summary: String, maker: String, icon: String, launch: String| {
            let mut dict = Dict::new();
            put(&mut dict, "id", id);
            put(&mut dict, "name", name);
            put(&mut dict, "summary", summary);
            put(&mut dict, "developer", maker);
            put(&mut dict, "icon", icon);
            put(&mut dict, "launch", launch);
            put(&mut dict, "source", Source::File.name());
            put(&mut dict, "verified", false);
            // Nothing holds it back from the person's files.
            put(&mut dict, "permissions", vec!["full".to_owned()]);
            dict
        };
        let mut rows = Vec::new();
        for app in Place::get().map(|place| place.installed()).unwrap_or_default() {
            let id = format!("{APPIMAGE}{}", app.key);
            let mut dict = row(id, app.name, app.summary, app.maker, app.icon, app.launch);
            put(&mut dict, "version", app.version);
            put(&mut dict, "bytes", app.bytes);
            put(&mut dict, "since", app.since);
            put(&mut dict, "mine", true);
            rows.push(dict);
        }
        if self.0.distribution.as_ref().is_some_and(|d| d.manager == Manager::Apt) {
            for app in debs::installed(&self.0.languages) {
                let icon = app.icon.to_string_lossy().into_owned();
                let id = format!("{DEB}{}", app.package);
                let mut dict = row(id, app.name, app.summary, app.maker, icon, app.launch);
                put(&mut dict, "version", app.version);
                put(&mut dict, "bytes", app.bytes);
                put(&mut dict, "since", app.since);
                put(&mut dict, "mine", false);
                rows.push(dict);
            }
        }
        for app in Runner::find().and_then(|runner| runner.installed().logged("the Android apps")).unwrap_or_default() {
            let icon = app.icon.to_string_lossy().into_owned();
            let id = format!("{ANDROID}{}", app.package);
            let mut dict = row(id, app.name, String::new(), String::new(), icon, app.launch);
            put(&mut dict, "version", app.version);
            put(&mut dict, "bytes", app.bytes);
            put(&mut dict, "since", 0_i64);
            put(&mut dict, "mine", true);
            // droiduin keeps it in a sandbox, and Settings has what it may use.
            put(&mut dict, "permissions", Vec::<String>::new());
            rows.push(dict);
        }
        rows
    }

    /// Whether `id` is an app here that came from a file. Blocking.
    pub(super) fn is_from_file(&self, id: &str) -> bool {
        if let Some(key) = id.strip_prefix(APPIMAGE) {
            return Place::get().is_ok_and(|place| place.installed().iter().any(|app| app.key == key));
        }
        if let Some(package) = id.strip_prefix(ANDROID) {
            return Runner::find().is_some_and(|runner| runner.has(package));
        }
        id.strip_prefix(DEB).is_some_and(|name| debs::installed(&self.0.languages).iter().any(|a| a.package == name))
    }

    /// At start: what a crash or a power cut left goes.
    pub async fn tidy_files() {
        let tidy = || {
            app_files::forget_icons();
            Place::get().map(|place| place.tidy())
        };
        blocking(tidy).await.logged("the folder of the apps from files");
    }
}

/// Something to install, all of it.
fn is_app(seen: &Seen) -> bool {
    matches!(seen.look.kind, FileKind::Deb | FileKind::AppImage | FileKind::Apk) && !seen.look.cut
}

fn describe_android(dict: &mut Dict, seen: &Seen) {
    let Some(found) = &seen.android else { return };
    put(dict, "accept", found.questions());
    put(dict, "why", found.refused.as_str());
    put(dict, "guarded", found.guarded);
    put(dict, "other-maker", found.other_maker);
    let signature = match found.signature {
        Signature::Good => "",
        Signature::None => "none",
        Signature::Broken => "broken",
    };
    put(dict, "signature", signature);
    if let Some((version, code)) = &found.here {
        put(dict, "here", if version.is_empty() { code.to_string() } else { version.clone() });
        put(dict, "here-id", format!("{ANDROID}{}", found.package));
        put(dict, "here-launch", if found.no_app { "" } else { seen.look.launch.as_str() });
        put(dict, "relation", relation(found.code.cmp(code) as i32));
    }
}

/// Installs or removes an Android app. Blocking.
fn change_android(kind: Kind, package: &str, seen: Option<&Seen>, accepted: &[String]) -> anyhow::Result<()> {
    let runner = Runner::find().ok_or_else(|| flatpak::Failure::error("runner", "no droiduin"))?;
    if let Kind::Remove { data } = kind {
        return runner.remove(package, data);
    }
    let seen = seen.ok_or_else(|| flatpak::Failure::error("gone", "no file"))?;
    let asked = seen.android.as_ref().map(crate::android::Inspected::questions).unwrap_or_default();
    if let Some(open) = asked.iter().find(|word| !accepted.contains(word)) {
        return Err(flatpak::Failure::error("conflict", format!("{package}: {open} was not agreed to")));
    }
    seen.open()?;
    runner.install(&seen.path, seen.look.bundle, accepted)
}

/// Bytes of the own files of the Android apps among `ids`. Blocking.
pub(super) fn own_files(ids: &[String]) -> HashMap<String, u64> {
    if !ids.iter().any(|id| id.starts_with(ANDROID)) {
        return HashMap::new();
    }
    let sizes = Runner::find().map(|runner| runner.sizes()).unwrap_or_default();
    sizes.into_iter().map(|(package, (_, own))| (format!("{ANDROID}{package}"), own)).collect()
}

/// Only Flathub's removals and those of this user's own files wait to be taken back; a package asks for the password.
pub(super) fn waits(source: Source, id: &str) -> bool {
    source == Source::Flathub || id.starts_with(APPIMAGE) || id.starts_with(ANDROID)
}

fn why_word(why: &str) -> &'static str {
    ["distribution", "architecture", "broken", "runner", "phone", "refused"]
        .into_iter()
        .find(|word| *word == why)
        .unwrap_or("other")
}

fn absolute(path: &str) -> Result<PathBuf, Error> {
    let path = PathBuf::from(path);
    if path.is_absolute() { Ok(path) } else { Err(Error::Failed("gone: the path is not absolute".to_owned())) }
}
