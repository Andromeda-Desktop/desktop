//! Newer versions of the installed apps, one by one, and the way back: what each app newly wants to touch, which
//! version stood here before, and which ones the person keeps back. Everything here blocks.

use std::collections::{HashMap, HashSet};
use std::path::{Path, PathBuf};
use std::{env, fs};

use anyhow::{Context, Result, bail};
use libflatpak::gio::Cancellable;
use libflatpak::glib::{Bytes, KeyFile, KeyFileFlags};
use libflatpak::prelude::*;
use libflatpak::{Installation, InstalledRef, Instance, QueryFlags, RefKind, RemoteRef};

use crate::access;
use crate::flatpak::{self, Progress, installations, permissions};

/// Flatpak's own list of what no update touches (`flatpak mask`), so other update tools leave these apps alone too.
const MASKED: &str = "masked";
/// How long the way back is offered after an update, in seconds.
const RECENT: i64 = 30 * 24 * 3600;

/// One app with another version on its source than the one here.
#[derive(Debug, PartialEq, Eq)]
pub struct Update {
    pub id: String,
    /// The version here.
    pub version: String,
    /// Bytes to download, with what the new version needs and is not here yet.
    pub download: u64,
    /// Permissions that the version here does not have, in the words of `Offer`.
    pub wants: Vec<String>,
    /// It runs: the new version comes with its next start.
    pub open: bool,
    /// The person said no to this version.
    pub kept: bool,
}

/// What `find` answers.
#[derive(Debug, Default)]
pub struct Found {
    pub apps: Vec<Update>,
    /// Runtimes and other parts that apps share: how many are old, and bytes to download.
    pub shared: (u32, u64),
}

/// An app that got another version lately.
#[derive(Debug, PartialEq, Eq)]
pub struct Past {
    pub id: String,
    pub version: String,
    /// The version before, which `go_back` brings.
    pub before: String,
    pub at: i64,
}

/// What Flatpak does not write down: the version that stood here before the one that does, and the ones kept back.
pub struct Notes {
    file: PathBuf,
    notes: KeyFile,
}

impl Notes {
    /// The file for this user.
    pub fn file() -> Result<PathBuf> {
        let state = env::var_os("XDG_STATE_HOME").map(PathBuf::from).filter(|p| p.is_absolute());
        let home = || env::var_os("HOME").map(|home| PathBuf::from(home).join(".local/state"));
        Ok(state.or_else(home).context("no HOME")?.join("andromeda/store/updates"))
    }

    pub fn open(file: &Path) -> Self {
        let notes = KeyFile::new();
        if file.exists()
            && let Err(e) = notes.load_from_file(file, KeyFileFlags::NONE)
        {
            log::warn!("{}: {e}; starting anew", file.display());
        }
        Self { file: file.to_owned(), notes }
    }

    fn save(&self) -> Result<()> {
        let dir = self.file.parent().context("no folder")?;
        fs::create_dir_all(dir).with_context(|| dir.display().to_string())?;
        let mut new = tempfile::NamedTempFile::new_in(dir)?;
        std::io::Write::write_all(&mut new, self.notes.to_data().as_bytes())?;
        new.persist(&self.file).with_context(|| self.file.display().to_string())?;
        Ok(())
    }

    fn get(&self, id: &str, key: &str) -> String {
        self.notes.string(id, key).map(Into::into).unwrap_or_default()
    }

    /// Compares the apps here (id, commit, version) with the last look. Also an update that another program made is
    /// noticed, so it can be taken back as well.
    fn look(&self, here: &[(String, String, String)], now: i64) {
        for (id, commit, version) in here {
            if !self.notes.has_key(id, "since").unwrap_or(false) {
                self.notes.set_int64(id, "since", now);
            }
            let last = self.get(id, "commit");
            if last == *commit {
                continue;
            }
            if !last.is_empty() {
                self.notes.set_string(id, "before", &last);
                self.notes.set_string(id, "before-version", &self.get(id, "version"));
                self.notes.set_int64(id, "at", now);
            }
            self.notes.set_string(id, "commit", commit);
            self.notes.set_string(id, "version", version);
        }
        let ids: HashSet<&str> = here.iter().map(|(id, ..)| id.as_str()).collect();
        for gone in self.notes.groups().iter().filter(|g| !ids.contains(g.as_str())) {
            let _ = self.notes.remove_group(gone);
        }
    }

    /// After going back there is no version before: the newer one is an update again.
    fn went_back(&self, id: &str, commit: &str, version: &str) {
        self.notes.set_string(id, "commit", commit);
        self.notes.set_string(id, "version", version);
        for key in ["before", "before-version", "at"] {
            let _ = self.notes.remove_key(id, key);
        }
    }

    pub fn kept(&self, id: &str, commit: &str) -> bool {
        self.get(id, "kept-from") == commit
    }

    /// Notes the no of `keep`, or takes it back.
    pub fn answer(&self, id: &str, commit: &str) -> Result<()> {
        self.keep(id, commit);
        self.save()
    }

    /// The version `commit` is the one the person does not want; empty forgets it.
    fn keep(&self, id: &str, commit: &str) {
        if commit.is_empty() {
            let _ = self.notes.remove_key(id, "kept-from");
        } else {
            self.notes.set_string(id, "kept-from", commit);
        }
    }

    /// The patterns `held` are off while the app at `commit` gets its update.
    fn free(&self, id: &str, held: &[String], commit: &str) {
        self.notes.set_string(id, "held", &held.join(";"));
        self.notes.set_string(id, "held-at", commit);
    }

    fn free_ended(&self, id: &str) {
        for key in ["held", "held-at"] {
            let _ = self.notes.remove_key(id, key);
        }
    }

    /// The updates that nobody saw end: (app, the patterns, the commit).
    fn freed(&self) -> Vec<(String, Vec<String>, String)> {
        let row = |id: &str| {
            let held = self.get(id, "held");
            let held: Vec<String> = held.split(';').filter(|p| !p.is_empty()).map(ToOwned::to_owned).collect();
            (!held.is_empty()).then(|| (id.to_owned(), held, self.get(id, "held-at")))
        };
        self.notes.groups().iter().filter_map(|g| row(g.as_str())).collect()
    }

    pub fn past(&self, now: i64) -> Vec<Past> {
        let row = |id: &str| {
            let at = self.notes.int64(id, "at").ok().filter(|at| now - at < RECENT)?;
            Some(Past {
                id: id.to_owned(),
                version: self.get(id, "version"),
                before: self.get(id, "before-version"),
                at,
            })
        };
        let mut rows: Vec<Past> = self.notes.groups().iter().filter_map(|g| row(g.as_str())).collect();
        rows.sort_by(|a, b| b.at.cmp(&a.at).then_with(|| a.id.cmp(&b.id)));
        rows
    }
}

/// The words of `new` that `old` does not cover. More of the same place, or the same with writing, is new.
fn wants(old: &[String], new: &[String]) -> Vec<String> {
    let has = |word: &str| old.iter().any(|w| w == word);
    // "talk:org.kde.*" covers "talk:org.kde.konsole", and a whole bus every service on it.
    let service = |kind: &str, name: &str| {
        let patterns = old.iter().filter_map(|w| w.strip_prefix(kind)?.strip_prefix(':')?.strip_suffix('*'));
        patterns.into_iter().any(|start| name.starts_with(start))
    };
    let covered = |word: &str| {
        has(word)
            || match word.split_once(':') {
                Some(("devices", device)) => device != "shm" && has("devices:all"),
                Some(("talk", name)) => has("bus:session") || service("talk", name),
                Some(("system", name)) => has("bus:system") || service("system", name),
                Some(("files", place)) => {
                    let (place, reads) = place.strip_suffix(":ro").map_or((place, false), |p| (p, true));
                    around(place).iter().any(|w| has(&format!("files:{w}")) || (reads && has(&format!("files:{w}:ro"))))
                }
                _ => false,
            }
    };
    new.iter().filter(|word| !covered(word)).cloned().collect()
}

/// The places that hold `place`, itself included, as Flatpak hands them out: "home" ends at the home folder, and "host"
/// leaves out the system's own folders and the sockets of the session.
fn around(place: &str) -> Vec<&str> {
    const CLOSED: [&str; 14] = [
        "xdg-run", "/run", "/tmp", "/var", "/etc", "/usr", "/dev", "/proc", "/sys", "/root", "/boot", "/lib", "/bin",
        "/app",
    ];
    let mut out = vec![place];
    out.extend(place.match_indices('/').map(|(at, _)| &place[..at]).filter(|p| !p.is_empty()));
    let under = |of: &str| place.strip_prefix(of).is_some_and(|rest| rest.is_empty() || rest.starts_with('/'));
    if place.starts_with('/') || place.starts_with("host") || under("xdg-run") {
        if under("/run/media") || !CLOSED.iter().any(|of| under(of)) {
            out.push("host");
        }
    } else {
        out.extend(["home", "~", "host"]);
    }
    out
}

/// What a new version wants beyond the words `old`, without what the person took from the app.
pub fn wanted(old: &[String], new: &[String], refused: &[String]) -> Vec<String> {
    let mut wanted = wants(old, new);
    wanted.retain(|w| !refused.iter().any(|r| r == w.strip_suffix(":ro").unwrap_or(w)));
    wanted
}

fn words(metadata: &Bytes) -> Result<Vec<String>> {
    let file = KeyFile::new();
    file.load_from_bytes(metadata, KeyFileFlags::NONE).context("the app's metadata")?;
    Ok(permissions(&file))
}

fn name_of(reference: &InstalledRef) -> String {
    reference.name().unwrap_or_default().into()
}

fn full(reference: &impl IsA<libflatpak::Ref>) -> String {
    reference.format_ref().unwrap_or_default().into()
}

/// What this installation keeps back, as Flatpak wrote it.
fn masked(installation: &Installation) -> Vec<String> {
    let list = installation.config(MASKED, Cancellable::NONE).unwrap_or_default();
    list.split(';').filter(|p| !p.is_empty()).map(ToOwned::to_owned).collect()
}

/// `flatpak mask` takes an id and a full name.
fn is_masked(patterns: &[String], app: &InstalledRef) -> bool {
    let (id, whole) = (name_of(app), full(app));
    patterns.iter().any(|p| *p == id || *p == whole)
}

/// Keeps every update tool away from the app, or lets them at it again.
fn mask(installation: &Installation, app: &InstalledRef, on: bool) -> Result<()> {
    let (id, whole) = (name_of(app), full(app));
    let before = masked(installation);
    let mut patterns: Vec<String> = before.iter().filter(|p| **p != id && **p != whole).cloned().collect();
    if on {
        patterns.push(whole);
        patterns.sort();
    }
    if patterns != before {
        installation.set_config_sync(MASKED, &patterns.join(";"), Cancellable::NONE).context("flatpak mask")?;
    }
    Ok(())
}

/// A removed app that comes again starts without a no from before.
pub fn forget(id: &str) -> Result<()> {
    for installation in installations()? {
        let before = masked(&installation);
        let own = format!("app/{id}/");
        let left: Vec<String> = before.iter().filter(|p| *p != id && !p.starts_with(&own)).cloned().collect();
        if left != before {
            installation.set_config_sync(MASKED, &left.join(";"), Cancellable::NONE).context("flatpak mask")?;
        }
    }
    Ok(())
}

/// The copy of the app that starts: the user's, or else the system's.
fn here(id: &str) -> Result<(Installation, InstalledRef)> {
    for installation in installations()? {
        if let Ok(app) = installation.current_installed_app(id, Cancellable::NONE) {
            return Ok((installation, app));
        }
    }
    bail!(flatpak::not_installed(id))
}

/// Every app here once: the copy that starts.
fn apps(installations: &[Installation]) -> Result<Vec<(usize, InstalledRef)>> {
    let mut seen = HashSet::new();
    let mut out = Vec::new();
    for (at, installation) in installations.iter().enumerate() {
        for app in installation.list_installed_refs_by_kind(RefKind::App, Cancellable::NONE)? {
            if app.is_current() && seen.insert(name_of(&app)) {
                out.push((at, app));
            }
        }
    }
    Ok(out)
}

fn state(apps: &[(usize, InstalledRef)]) -> Vec<(String, String, String)> {
    let row = |app: &InstalledRef| {
        (name_of(app), app.commit().unwrap_or_default().into(), app.appdata_version().unwrap_or_default().into())
    };
    apps.iter().map(|(_, app)| row(app)).collect()
}

/// What the sources of one installation have, by their full names.
struct Remotes<'a> {
    installation: &'a Installation,
    lists: HashMap<String, HashMap<String, RemoteRef>>,
    error: Option<anyhow::Error>,
}

impl<'a> Remotes<'a> {
    fn new(installation: &'a Installation) -> Self {
        Self { installation, lists: HashMap::new(), error: None }
    }

    /// The version its source has when that is another one than the one here.
    fn newer(&mut self, installed: &InstalledRef) -> Option<&RemoteRef> {
        let origin = String::from(installed.origin()?);
        if !self.lists.contains_key(&origin) {
            // One source that does not answer never hides the updates of another.
            let list = self.installation.list_remote_refs_sync_full(&origin, QueryFlags::NONE, Cancellable::NONE);
            let list = list.unwrap_or_else(|e| {
                log::warn!("updates from {origin}: {e}");
                self.error = Some(e.into());
                Vec::new()
            });
            self.lists.insert(origin.clone(), list.into_iter().map(|r| (full(&r), r)).collect());
        }
        let found = self.lists.get(&origin)?.get(&full(installed))?;
        (found.commit() != installed.commit()).then_some(found)
    }
}

/// Asks every source for newer versions of what is here. Fails only when no source answers.
pub fn find(notes: &Path, now: i64) -> Result<Found> {
    let installations = installations()?;
    let apps = apps(&installations)?;
    let notes = Notes::open(notes);
    notes.look(&state(&apps), now);
    notes.save()?;
    let overrides = flatpak::overrides()?;
    let open: HashSet<String> =
        Instance::all().iter().filter(|i| i.is_running()).filter_map(|i| i.app().map(Into::into)).collect();

    let mut found = Found::default();
    let (mut asked, mut error) = (false, None);
    for (at, installation) in installations.iter().enumerate() {
        let patterns = masked(installation);
        let mut remotes = Remotes::new(installation);
        for (_, app) in apps.iter().filter(|(n, _)| *n == at) {
            let Some(newer) = remotes.newer(app) else { continue };
            let id = name_of(app);
            let old = words(&app.load_metadata(Cancellable::NONE)?)?;
            let new = newer.metadata().map(|m| words(&m)).transpose()?.unwrap_or_default();
            let refused = access::refused(&overrides, &id).unwrap_or_default();
            let wants = wanted(&old, &new, &refused);
            // Kept from one version, the app is offered the next one. A mask of somebody else holds for all of them.
            let from = notes.get(&id, "kept-from");
            let kept = is_masked(&patterns, app) && (from.is_empty() || newer.commit().is_some_and(|c| c == from));
            found.apps.push(Update {
                version: app.appdata_version().unwrap_or_default().into(),
                download: flatpak::update_size(installation, &full(app)).unwrap_or_else(|e| {
                    log::warn!("the size of {id}'s update: {e:#}");
                    newer.download_size()
                }),
                open: open.contains(&id),
                id,
                wants,
                kept,
            });
        }
        for (_, newer) in old_parts(installation, &mut remotes)? {
            found.shared.0 += 1;
            found.shared.1 += newer;
        }
        asked |= remotes.lists.values().any(|l| !l.is_empty());
        error = error.or(remotes.error);
    }
    match error {
        Some(e) if !asked => Err(e),
        _ => Ok(found),
    }
}

/// Runtimes and their add-ons with a newer version: (full name, bytes to download).
fn old_parts(installation: &Installation, remotes: &mut Remotes) -> Result<Vec<(String, u64)>> {
    let mut out = Vec::new();
    let patterns = masked(installation);
    for part in installation.list_installed_refs_by_kind(RefKind::Runtime, Cancellable::NONE)? {
        // Translations and debug files come along with their app or runtime.
        let name = name_of(&part);
        if is_masked(&patterns, &part) || [".Locale", ".Debug", ".Sources"].iter().any(|end| name.ends_with(end)) {
            continue;
        }
        if let Some(newer) = remotes.newer(&part) {
            out.push((full(&part), newer.download_size()));
        }
    }
    Ok(out)
}

/// Puts the patterns that held an app back, each as it was written.
fn put_back(installation: &Installation, held: &[String]) -> Result<()> {
    let mut patterns = masked(installation);
    patterns.extend_from_slice(held);
    patterns.sort();
    patterns.dedup();
    installation.set_config_sync(MASKED, &patterns.join(";"), Cancellable::NONE).context("flatpak mask")
}

/// Brings the newest version of an app, also of one that was kept back. It fails before anything is fetched when that
/// version wants more than the one here and the words `accepted` cover.
pub fn update(
    id: &str,
    notes: &Path,
    accepted: &[String],
    cancel: &Cancellable,
    progress: Box<Progress>,
) -> Result<()> {
    let (installation, app) = here(id)?;
    let (name, whole) = (name_of(&app), full(&app));
    let held: Vec<String> = masked(&installation).into_iter().filter(|p| *p == name || *p == whole).collect();
    let refused = access::refused(&flatpak::overrides()?, id).unwrap_or_default();
    let accepted = accepted.to_vec();
    let beyond = move |old: &[String], new: &[String]| wanted(&[old, &accepted].concat(), new, &refused);
    if !held.is_empty() {
        // On disk first: the next run of the daemon keeps the app back again when this one does not get to it.
        let notes = Notes::open(notes);
        notes.free(id, &held, &app.commit().unwrap_or_default());
        notes.save()?;
    }
    mask(&installation, &app, false)?;
    let done = flatpak::update(&installation, &[whole], None, Some(Box::new(beyond)), cancel, progress);
    if done.is_err() && !held.is_empty() {
        put_back(&installation, &held)?;
    }
    let notes = Notes::open(notes);
    if done.is_ok() {
        notes.keep(id, "");
    }
    // One of an earlier run that could not be put back stays noted when this update fails too.
    if done.is_ok() || !held.is_empty() {
        notes.free_ended(id);
    }
    let saved = notes.save();
    done.and(saved)
}

/// Ends the updates of kept apps that were cut off: an app that is still at its version is kept back as before, one that
/// got the new version is not.
pub fn finish(notes: &Path) -> Result<()> {
    let notes = Notes::open(notes);
    let freed = notes.freed();
    if freed.is_empty() {
        return Ok(());
    }
    for (id, held, commit) in freed {
        if let Ok((installation, app)) = here(&id) {
            if app.commit().unwrap_or_default() == commit {
                // Nobody is there for a password; an app of the whole computer may need one.
                installation.set_no_interaction(true);
                if let Err(e) = put_back(&installation, &held) {
                    log::warn!("{id} is not kept back: {e:#}");
                    continue;
                }
            } else {
                notes.keep(&id, "");
            }
        }
        notes.free_ended(&id);
    }
    notes.save()
}

/// Brings the runtimes and other shared parts up to date.
pub fn update_shared(cancel: &Cancellable, progress: impl Fn(u64, u64) + Clone + 'static) -> Result<()> {
    for installation in installations()? {
        let parts = old_parts(&installation, &mut Remotes::new(&installation))?;
        if !parts.is_empty() {
            let names: Vec<String> = parts.into_iter().map(|(name, _)| name).collect();
            flatpak::update(&installation, &names, None, None, cancel, Box::new(progress.clone()))?;
        }
    }
    Ok(())
}

/// The version from before the last update. The app then stays at it until its source has yet another one.
pub fn go_back(id: &str, notes: &Path, cancel: &Cancellable, progress: Box<Progress>) -> Result<()> {
    let (installation, app) = here(id)?;
    let from = String::from(app.commit().unwrap_or_default());
    let before = Notes::open(notes).get(id, "before");
    if before.is_empty() {
        bail!("no version before this one is known");
    }
    flatpak::update(&installation, &[full(&app)], Some(&before), None, cancel, progress)?;
    let (_, now) = here(id)?;
    mask(&installation, &now, true)?;
    // Opened again: another call may have looked meanwhile.
    let notes = Notes::open(notes);
    notes.went_back(id, &before, &now.appdata_version().unwrap_or_default());
    notes.keep(id, &from);
    notes.save()
}

/// What is noted of Android apps, after a look at those here: (id, number of the version, its name). Of a number the
/// person said no to, `kept` tells.
pub fn android(notes: &Path, here: &[(String, String, String)], now: i64) -> Result<Notes> {
    let notes = Notes::open(&notes.with_file_name("android-updates"));
    notes.look(here, now);
    notes.save()?;
    Ok(notes)
}

/// Says no to the version that is offered, or takes the no back.
pub fn keep(id: &str, notes: &Path, keep: bool) -> Result<()> {
    let (installation, app) = here(id)?;
    let mut offered = String::new();
    if keep {
        let mut remotes = Remotes::new(&installation);
        offered = remotes.newer(&app).and_then(RemoteRef::commit).map(Into::into).unwrap_or_default();
        if offered.is_empty() {
            return Err(remotes.error.unwrap_or_else(|| anyhow::anyhow!("there is no update of {id}")));
        }
    }
    mask(&installation, &app, keep)?;
    let notes = Notes::open(notes);
    notes.keep(id, &offered);
    notes.save()
}

/// An app as its owner sees it.
#[derive(Debug)]
pub struct Yours {
    pub id: String,
    /// What the app calls itself, for one that the catalogue does not know.
    pub name: String,
    pub version: String,
    /// Installed for this user; else for everyone on the computer.
    pub mine: bool,
    pub bytes: u64,
    /// What it may touch now, without what the person took from it.
    pub permissions: Vec<String>,
    /// When the store first saw it here.
    pub since: i64,
}

/// Every app here, by name.
pub fn yours(notes: &Path, now: i64) -> Result<Vec<Yours>> {
    let installations = installations()?;
    let apps = apps(&installations)?;
    let notes = Notes::open(notes);
    notes.look(&state(&apps), now);
    notes.save()?;
    let overrides = flatpak::overrides()?;
    let row = |(at, app): &(usize, InstalledRef)| -> Result<Yours> {
        let id = name_of(app);
        let refused = access::refused(&overrides, &id).unwrap_or_default();
        let mut permissions = words(&app.load_metadata(Cancellable::NONE)?)?;
        for more in access::granted(&overrides, &id) {
            if !permissions.contains(&more) {
                permissions.push(more);
            }
        }
        permissions.retain(|w| !refused.iter().any(|r| r == w.strip_suffix(":ro").unwrap_or(w)));
        Ok(Yours {
            name: app.appdata_name().map_or_else(|| id.clone(), Into::into),
            version: app.appdata_version().unwrap_or_default().into(),
            mine: installations[*at].is_user(),
            bytes: app.installed_size(),
            permissions,
            since: notes.notes.int64(&id, "since").unwrap_or(now),
            id,
        })
    };
    let mut rows = apps.iter().map(row).collect::<Result<Vec<Yours>>>()?;
    rows.sort_by_cached_key(|app| app.name.to_lowercase());
    Ok(rows)
}

/// The apps that got another version in the last 30 days, the latest first.
pub fn past(notes: &Path, now: i64) -> Result<Vec<Past>> {
    let installations = installations()?;
    let notes = Notes::open(notes);
    notes.look(&state(&apps(&installations)?), now);
    notes.save()?;
    Ok(notes.past(now))
}

#[cfg(test)]
mod tests {
    use super::*;

    fn list(words: &[&str]) -> Vec<String> {
        words.iter().map(ToString::to_string).collect()
    }

    #[test]
    fn only_what_reaches_further_is_asked_about() {
        let old = list(&["files:home", "files:xdg-run/x:ro", "network"]);
        assert!(wants(&old, &old).is_empty());
        assert!(
            wants(&old, &list(&["files:xdg-music", "files:home:ro", "network"])).is_empty(),
            "inside the home folder"
        );
        assert_eq!(wants(&old, &list(&["files:host:ro", "devices:all"])), ["files:host:ro", "devices:all"]);
        assert_eq!(wants(&list(&["files:xdg-music:ro"]), &list(&["files:xdg-music"])), ["files:xdg-music"], "writing");
        assert_eq!(wants(&[], &list(&["network"])), ["network"]);
        // An older app that starts to listen, or to read passwords.
        let all = list(&["files:host", "devices:all", "talk:org.kde.*"]);
        assert!(
            wants(&all, &list(&["files:/media/x", "files:~/.ssh", "devices:input", "talk:org.kde.konsole"])).is_empty()
        );
        let more = [
            "files:xdg-run/pipewire-0",
            "files:/run/docker.sock",
            "sockets:pulseaudio",
            "talk:org.freedesktop.secrets",
        ];
        assert_eq!(wants(&all, &list(&more)), more);
        assert_eq!(wants(&old, &list(&["files:/media"])), ["files:/media"], "not in the home folder");
        assert!(
            wants(&list(&["files:xdg-pictures", "bus:session"]), &list(&["files:xdg-pictures/a", "talk:a.b"]))
                .is_empty()
        );
    }

    fn here(commit: &str, version: &str) -> Vec<(String, String, String)> {
        vec![("org.a.A".to_owned(), commit.to_owned(), version.to_owned())]
    }

    #[test]
    fn an_update_reaches_only_as_far_as_was_accepted() {
        let new = list(&["files:host", "network", "devices:all"]);
        let beyond = |accepted: &[&str], refused: &[&str]| {
            wanted(&[list(&["network"]), list(accepted)].concat(), &new, &list(refused))
        };
        assert_eq!(beyond(&[], &[]), ["files:host", "devices:all"]);
        assert!(beyond(&["files:host", "devices:all"], &[]).is_empty());
        assert_eq!(beyond(&["files:host:ro", "devices:all"], &[]), ["files:host"], "writing was not accepted");
        assert_eq!(beyond(&["files:host"], &[]), ["devices:all"]);
        assert!(beyond(&["devices:all"], &["files:host"]).is_empty(), "taken from it, so nothing to ask");
    }

    #[test]
    fn an_update_that_nobody_saw_end_is_noted() -> Result<()> {
        let tmp = tempfile::tempdir()?;
        let file = tmp.path().join("updates");
        let notes = Notes::open(&file);
        notes.keep("org.a.A", "c2");
        let held = list(&["app/org.a.A/x86_64/stable", "org.a.A"]);
        notes.free("org.a.A", &held, "c1");
        notes.save()?;
        let notes = Notes::open(&file);
        assert_eq!(notes.freed(), [("org.a.A".to_owned(), held, "c1".to_owned())]);
        notes.free_ended("org.a.A");
        assert!(notes.freed().is_empty());
        assert_eq!(notes.get("org.a.A", "kept-from"), "c2");
        Ok(())
    }

    #[test]
    fn an_app_without_a_first_day_gets_one() -> Result<()> {
        let tmp = tempfile::tempdir()?;
        let notes = Notes::open(&tmp.path().join("updates"));
        notes.went_back("org.a.A", "c1", "1.0");
        notes.look(&here("c1", "1.0"), 100);
        notes.look(&here("c1", "1.0"), 200);
        assert_eq!(notes.notes.int64("org.a.A", "since")?, 100);
        Ok(())
    }

    #[test]
    fn the_version_before_is_remembered() -> Result<()> {
        let tmp = tempfile::tempdir()?;
        let file = tmp.path().join("store/updates");
        let notes = Notes::open(&file);
        notes.look(&here("c1", "1.0"), 100);
        assert!(notes.past(100).is_empty(), "the first look knows of no update");
        notes.look(&here("c2", "2.0"), 200);
        notes.look(&here("c2", "2.0"), 300);
        notes.save()?;
        let notes = Notes::open(&file);
        let past = |version: &str, before: &str, at| {
            vec![Past { id: "org.a.A".into(), version: version.into(), before: before.into(), at }]
        };
        assert_eq!(notes.past(300), past("2.0", "1.0", 200));
        assert!(notes.past(200 + RECENT).is_empty(), "old news");

        notes.went_back("org.a.A", "c1", "1.0");
        notes.keep("org.a.A", "c2");
        notes.look(&here("c1", "1.0"), 400);
        assert!(notes.past(400).is_empty(), "going back is not an update");
        assert_eq!(notes.get("org.a.A", "kept-from"), "c2");
        notes.look(&here("c3", "3.0"), 500);
        assert_eq!(notes.past(500), past("3.0", "1.0", 500));

        notes.look(&[], 600);
        assert!(notes.past(600).is_empty() && notes.get("org.a.A", "commit").is_empty(), "the app is removed");
        Ok(())
    }
}
