//! The folder kept up to date: an export that is written again when the settings change, never over a change made
//! from outside.

use crate::apps::{Apps, Present};
use crate::disk::Kind;
use crate::file::{self, Head, Setup};
use crate::filter::{self, Options};
use crate::gather::{self, Pictures, Tree};
use crate::plan::{self, LAYERS};
use crate::state::State;
use crate::steps::System;
use crate::switch::{PRIVATE, Setups, refuse};
use crate::{DEFAULT_NAME, Fail, Part, Reason, carry, own, utc};
use anyhow::{Context, Result};
use serde::{Deserialize, Serialize};
use std::collections::{BTreeMap, BTreeSet};
use std::path::{Path, PathBuf};

pub const RECORD: &str = "folder.json";
/// The most folders of data and of your own files a watch list names.
const WATCHED: usize = 1000;

/// The `folder.json` of the setups folder; absent means no folder is kept.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
struct Record {
    path: PathBuf,
    parts: BTreeSet<Part>,
    /// The kept parts and those no longer kept that the next write takes out.
    had: BTreeSet<Part>,
    /// What each name we wrote may hold, empty for absent: one checksum, or two while a write is under way. Nothing
    /// at all for a folder that held a setup before it was chosen.
    last: BTreeMap<String, BTreeSet<String>>,
    writing: bool,
    /// The pictures the settings named at the last export, as paths below home.
    pictures: BTreeSet<String>,
    /// The apps that were installed here when the folder was last written or an import of it was kept: one of these
    /// that is gone now was removed here.
    #[serde(default)]
    apps: Apps,
}

/// One export of this desktop for the folder.
struct Export {
    setup: Setup,
    /// The pictures the settings name, as paths below home.
    pictures: BTreeSet<String>,
    /// What is installed here, with the apps part.
    present: Option<Present>,
    /// The values of the system part that this computer could not give.
    unread: BTreeSet<String>,
}

/// What an import of the kept folder read there.
#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct Imported {
    path: PathBuf,
    checksums: BTreeMap<String, String>,
}

/// What a write of the folder did.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize)]
#[serde(rename_all = "lowercase")]
pub enum Wrote {
    Written,
    /// The folder already holds what would be written.
    Same,
    Off,
    /// A setup waits to be kept or undone.
    Waiting,
    /// Something else changed the folder.
    Outside,
}

#[derive(Debug, Clone, Serialize)]
pub struct Problem {
    pub code: &'static str,
    pub message: String,
    pub hint: &'static str,
}

/// What to watch so that no change of the folder's content goes unnoticed; a name that is not there yet counts.
#[derive(Debug, Default, Serialize)]
pub struct Watch {
    pub files: BTreeSet<PathBuf>,
    /// Folders in which any name counts.
    pub folders: BTreeSet<PathBuf>,
}

#[derive(Debug, Default, Serialize)]
pub struct Status {
    pub path: Option<PathBuf>,
    pub parts: BTreeSet<Part>,
    /// The names something else changed; empty when nothing did.
    pub outside: Vec<String>,
    /// Why the changed folder cannot be read as a setup.
    pub error: Option<Problem>,
    pub watch: Watch,
}

fn only(checksums: BTreeMap<String, String>) -> BTreeMap<String, BTreeSet<String>> {
    checksums.into_iter().map(|(name, checksum)| (name, BTreeSet::from([checksum]))).collect()
}

fn off() -> anyhow::Error {
    refuse("folder-off", "No folder is kept up to date.", "andromeda-setup folder set DIR turns it on.")
}

/// The numbers of a version such as `andromeda v2026.12.1`, which order releases.
fn release(version: &str) -> Vec<u64> {
    version.split(|c: char| !c.is_ascii_digit()).filter_map(|number| number.parse().ok()).collect()
}

/// Whether the reader refused what it read; anything else that failed may work the next time.
fn refused(error: &anyhow::Error) -> bool {
    error.downcast_ref::<Fail>().is_some_and(|fail| fail.code != "failed")
}

fn problem(error: anyhow::Error) -> Problem {
    let fail = Fail::of(error);
    Problem { code: fail.code, message: fail.message, hint: fail.hint }
}

impl Setups<'_> {
    fn record_file(&self) -> PathBuf {
        self.root.join(RECORD)
    }

    fn folder_record(&self) -> Result<Option<Record>> {
        let file = self.record_file();
        let Some(bytes) = self.disk.read(&file)? else { return Ok(None) };
        serde_json::from_slice(&bytes).map(Some).map_err(|_| {
            let message = format!("{} is damaged.", file.display());
            refuse("damaged-setup", message, "Run andromeda-setup folder off, then choose the folder again.")
        })
    }

    fn write_record(&self, record: &Record) -> Result<()> {
        Ok(self.disk.replace(&self.record_file(), &serde_json::to_vec_pretty(record)?, PRIVATE)?)
    }

    /// What `apply` notes of the setup `file` it read at `path`, when that is the kept folder.
    pub(crate) fn imported(&self, path: &Path, file: &Setup) -> Result<Option<Imported>> {
        // Only a folder is read with these checksums.
        if file.read.is_empty() {
            return Ok(None);
        }
        let Some(record) = self.folder_record()? else { return Ok(None) };
        let path = self.disk.canonical(&std::path::absolute(path)?)?;
        let kept = self.disk.canonical(&record.path)? == path;
        Ok(kept.then(|| Imported { path, checksums: file.read.clone() }))
    }

    /// What was imported from the kept folder is ours from now on.
    pub(crate) fn folder_adopt(&self, imported: Imported) -> Result<()> {
        // A damaged record holds nothing to bring up to date; choosing the folder again writes a new one.
        let Some(bytes) = self.disk.read(&self.record_file())? else { return Ok(()) };
        let Ok(mut record) = serde_json::from_slice::<Record>(&bytes) else { return Ok(()) };
        if self.disk.canonical(&record.path)? != imported.path {
            return Ok(());
        }
        let absent = record.last.into_keys().map(|name| (name, String::new()));
        record.last = only(absent.chain(imported.checksums).collect());
        record.writing = false;
        self.note_installed(&mut record);
        self.write_record(&record)
    }

    /// The folder is ours as it stands: what is installed now is what it is compared with from here on.
    fn note_installed(&self, record: &mut Record) {
        if record.parts.contains(&Part::Apps) {
            record.apps = gather::installed(self.host).base(&record.apps);
        }
    }

    fn waiting(&self) -> Result<bool> {
        Ok(match self.current()? {
            Some(number) => self.state(number)? == Some(State::Switched),
            None => false,
        })
    }

    /// The names that hold something we did not put there, sorted.
    fn changed(&self, record: &Record) -> Result<Vec<String>> {
        if record.last.is_empty() {
            let mut names = BTreeSet::from([file::SETUP.to_owned(), file::LOCK.to_owned()]);
            // A lock that cannot be read names nothing more; the two documents are changed either way.
            if let Ok(Some((listed, _))) = file::folder_lock(self.disk, &record.path) {
                names.extend(listed);
            }
            return Ok(names.into_iter().collect());
        }
        let now = file::folder_state(self.disk, &record.path, record.last.keys())?;
        let ours = |name: &String, checksum: &String| record.last.get(name).is_some_and(|set| set.contains(checksum));
        let mut changed: Vec<String> =
            now.into_iter().filter(|(name, checksum)| !ours(name, checksum)).map(|(name, _)| name).collect();
        // The lock of a write of ours that was stopped holds no checksum of either state.
        if record.writing && matches!(file::folder_lock(self.disk, &record.path), Ok(Some((_, true)))) {
            changed.retain(|name| name != file::LOCK);
        }
        Ok(changed)
    }

    /// What an export of this desktop into the folder at `path` holds; `head` is what stands there now.
    fn build(&self, path: &Path, parts: &BTreeSet<Part>, head: Option<&Head>) -> Result<Export> {
        let mut pictures = Pictures::new(&self.dirs.home);
        let private = |name: &str| filter::secret(name) || pictures.home().found_in(name);
        let name = head.map(|head| head.name.clone()).filter(|name| !private(name));
        let owners = self.host.owners(None)?;
        let mut inputs = gather::inputs(&owners, self.dirs, self.scopes, self.disk, parts, Some(path))?;
        let present = gather::outside(self.host, parts, &mut inputs)?;
        let system = inputs.left_out.iter().filter(|item| item.owner == "system");
        let unread = system.map(|item| item.path.clone()).collect();
        let options = Options {
            parts: parts.clone(),
            name: name.unwrap_or_else(|| DEFAULT_NAME.to_owned()),
            created: head.and_then(|head| head.created),
        };
        let setup = filter::build(self.scopes, &inputs, &options, &mut pictures).0;
        let pictures = pictures.places().map(str::to_owned).collect();
        Ok(Export { setup, pictures, present, unread })
    }

    /// The setup in the folder when a write has to look at it: it may hold parts this computer never kept there, or
    /// a newer Andromeda made it, or `merges`: what it lists goes into what is written. The inner error: the folder
    /// cannot be read as it stands.
    fn theirs(&self, record: &Record, head: Option<&Head>, newer: bool, merges: bool) -> Result<Result<Option<Setup>>> {
        let document = BTreeSet::from([file::SETUP.to_owned()]);
        if file::folder_state(self.disk, &record.path, &document)?.values().all(String::is_empty) {
            return Ok(Ok(None));
        }
        if !newer && !merges && head.is_some_and(|head| head.parts.is_subset(&record.had)) {
            return Ok(Ok(None));
        }
        match self.host.read(&record.path, record.writing) {
            Ok(setup) => Ok(Ok(Some(setup))),
            Err(error) if refused(&error) => Ok(Err(error)),
            Err(error) => Err(error),
        }
    }

    /// Whether reading `setup` leaves something out as unknown to this version.
    fn beyond_us(&self, setup: &Setup) -> Result<bool> {
        let (_, left) = plan::admitted(self.scopes, setup, setup.head.parts.clone(), &self.dirs.home)?;
        let mut files = setup.files.keys().filter(|name| name.starts_with("files/"));
        let unknown = |name: &String| self.scopes.file_part(name).is_none();
        Ok(files.any(unknown) || left.iter().any(|item| item.reason == Reason::Unknown))
    }

    fn created_now(&self) -> Result<toml::value::Datetime> {
        utc(self.host.now()).parse().context("the clock")
    }

    /// Writes the folder when it does not hold what this desktop gives it. The record names both states before the
    /// first change, so a write that was stopped is not taken for a change from outside.
    fn update(&self, mut record: Record, force: bool) -> Result<Wrote> {
        let stored = record.clone();
        let head = file::folder_head(self.disk, &record.path)?;
        let Export { mut setup, pictures, present, unread } = self.build(&record.path, &record.parts, head.as_ref())?;
        let ours = release(&setup.head.andromeda);
        let newer = head.as_ref().is_some_and(|head| release(&head.andromeda) > ours);
        let listed = head.as_ref().is_some_and(|head| head.parts.contains(&Part::Apps));
        let merges = !unread.is_empty() || (present.is_some() && listed);
        let theirs = match self.theirs(&record, head.as_ref(), newer, merges)? {
            Ok(theirs) => theirs,
            // Only `force` writes over a folder that cannot be read, and then without what it held.
            Err(_) if force => None,
            Err(_) if !self.changed(&record)?.is_empty() => return Ok(Wrote::Outside),
            Err(error) => return Err(error),
        };
        if let Some(theirs) = &theirs {
            if newer && !force && self.beyond_us(theirs)? {
                return Err(file::newer().into());
            }
            let dropped = &record.had - &record.parts;
            carry::carry(self.scopes, &mut setup, theirs, &record.parts, &dropped, &self.dirs.home)?;
            let system = System::carried(&theirs.system);
            setup.system.extend(system.into_iter().filter(|(key, _)| unread.contains(key)));
        }
        let mut base = Apps::default();
        if let Some(present) = &present {
            let listed = theirs.as_ref().map(|theirs| theirs.apps.clone()).unwrap_or_default();
            setup.apps = present.merged(&listed, &record.apps, force);
            gather::check_app_count(&setup.apps)?;
            base = present.base(&record.apps);
        }
        record.pictures = pictures;
        let mut planned = file::checksums(&setup)?;
        let names: BTreeSet<String> = planned.keys().chain(record.last.keys()).cloned().collect();
        let current = file::folder_state(self.disk, &record.path, &names)?;
        let same = current.iter().all(|(name, now)| planned.get(name).map_or("", String::as_str) == now);
        // The export takes a while, and something else may have changed the folder meanwhile.
        if !same && !force && !self.changed(&record)?.is_empty() {
            return Ok(Wrote::Outside);
        }
        if !same {
            setup.head.created = Some(self.created_now()?);
            planned = file::checksums(&setup)?;
            let mut known: Vec<String> = record.last.keys().cloned().collect();
            // Under `force` the document is ours also when the folder's lock cannot say so.
            if force {
                known.push(file::SETUP.to_owned());
            }
            record.last = current
                .into_iter()
                .map(|(name, now)| {
                    let next = planned.get(&name).cloned().unwrap_or_default();
                    (name, BTreeSet::from([now, next]))
                })
                .collect();
            record.writing = true;
            // Until the write is done the folder may still list what either state knows of.
            record.apps = record.apps.union(&base);
            self.write_record(&record)?;
            file::write_folder_on(self.disk, &setup, &record.path, true, &known)?;
        }
        record.last = only(planned);
        record.writing = false;
        record.apps = base;
        // Taken out once: what stands there of these parts from now on is another computer's.
        record.had = record.parts.clone();
        if !same || record != stored {
            self.write_record(&record)?;
        }
        Ok(if same { Wrote::Same } else { Wrote::Written })
    }

    /// Writes the kept folder. `force`: this desktop wins over a change from outside.
    pub fn folder_write(&self, force: bool) -> Result<Wrote> {
        if self.folder_record()?.is_none() {
            return Ok(Wrote::Off);
        }
        let _lock = self.lock()?;
        self.recover_held(false)?;
        let Some(record) = self.folder_record()? else { return Ok(Wrote::Off) };
        if self.waiting()? {
            return Ok(Wrote::Waiting);
        }
        self.update(record, force)
    }

    /// Keeps the folder at `path` up to date. `true`: it holds a setup that is not ours to replace, and nothing was
    /// written there.
    pub fn folder_set(&self, path: &Path, parts: BTreeSet<Part>) -> Result<bool> {
        let _lock = self.lock()?;
        self.recover_held(false)?;
        if self.waiting()? {
            return Err(refuse("waiting", "A setup waits to be kept.", "Keep or undo it first."));
        }
        // A damaged record is replaced by the new choice.
        let stored = self.disk.read(&self.record_file())?;
        let before: Option<Record> = stored.as_deref().and_then(|bytes| serde_json::from_slice(bytes).ok());
        let same = match &before {
            Some(before) => self.disk.canonical(&before.path)? == self.disk.canonical(path)?,
            None => false,
        };
        let had = match &before {
            Some(before) if same => &before.had | &parts,
            Some(_) | None => parts.clone(),
        };
        let (last, pictures) = (BTreeMap::new(), BTreeSet::new());
        let apps = before.as_ref().filter(|_| same && parts.contains(&Part::Apps)).map(|before| before.apps.clone());
        let apps = apps.unwrap_or_default();
        let mut record = Record { path: path.to_owned(), parts, had, last, writing: false, pictures, apps };
        let ours = match before {
            Some(before) if same && self.changed(&before)?.is_empty() => Some(before),
            Some(_) | None => None,
        };
        if let Some(before) = ours {
            record.last = before.last;
            record.writing = before.writing;
            record.pictures = before.pictures;
            self.write_record(&record)?;
            return Ok(self.update(record, false)? == Wrote::Outside);
        }
        let outside = file::holds_setup(self.disk, path)?;
        if !outside {
            let Export { mut setup, pictures, present, .. } = self.build(path, &record.parts, None)?;
            setup.head.created = Some(self.created_now()?);
            file::write_folder_on(self.disk, &setup, path, false, &[])?;
            record.last = only(file::checksums(&setup)?);
            record.pictures = pictures;
            record.apps = present.map(|present| present.base(&record.apps)).unwrap_or_default();
        }
        self.write_record(&record)?;
        Ok(outside)
    }

    /// Stops keeping the folder, which stays as it is.
    pub fn folder_off(&self) -> Result<()> {
        let _lock = self.lock()?;
        Ok(self.disk.remove_synced(&self.record_file())?)
    }

    /// What is in the folder now is taken as ours, after it was imported.
    pub fn folder_take(&self) -> Result<()> {
        let _lock = self.lock()?;
        self.recover_held(false)?;
        let Some(mut record) = self.folder_record()? else { return Err(off()) };
        if !file::holds_setup(self.disk, &record.path)? {
            return Err(Fail::not_found(format!("{} holds no setup.", record.path.display())).into());
        }
        let mut names = BTreeSet::from([file::SETUP.to_owned(), file::LOCK.to_owned()]);
        if let Some((listed, _)) = file::folder_lock(self.disk, &record.path)? {
            names.extend(listed);
        }
        record.last = only(file::folder_state(self.disk, &record.path, &names)?);
        record.writing = false;
        self.note_installed(&mut record);
        self.write_record(&record)
    }

    /// Everything an export into the folder reads, taken from the lists `gather::inputs` reads by, and what says
    /// which setup is in use.
    fn watch(&self, record: &Record) -> Result<Watch> {
        let mut watch = Watch::default();
        let files = &mut watch.files;
        // The settings files the owners read, and what those include.
        files.extend(self.scopes.owned.iter().filter_map(|entry| self.dirs.entry(entry)));
        watch.folders.insert(self.dirs.config.join("andromeda/shell"));
        for included in self.includes()? {
            if self.kind_if_allowed(&self.disk.real(&included)?)? == Some(Kind::Folder) {
                watch.folders.insert(included);
            } else {
                files.insert(included);
            }
        }
        let mut roots = Vec::new();
        for rule in gather::rules(self.scopes, &record.parts) {
            let path = gather::rule_path(self.dirs, rule);
            if rule.folder {
                roots.push((Tree::Data, path));
            } else {
                files.insert(path);
            }
        }
        if gather::reads_apps(&record.parts) {
            for app in self.scopes.apps() {
                files.insert(gather::app_path(self.dirs, app));
                files.extend(gather::default_files(self.dirs, app));
            }
        }
        if record.parts.contains(&Part::Files) {
            let check = own::Check::new(self.disk, self.dirs)?;
            for entry in own::read(self.disk, &self.root)? {
                if check.private(self.disk, &entry)? {
                    continue;
                }
                let path = self.dirs.home.join(entry);
                if self.kind_if_allowed(&path)? == Some(Kind::Folder) {
                    roots.push((Tree::Own, path));
                } else {
                    files.insert(path);
                }
            }
        }
        if record.parts.contains(&Part::System) {
            files.extend(["etc/locale.conf", "etc/localtime"].map(|name| self.host.root().join(name)));
        }
        // What an install or a removal changes is a name directly in these; nothing below them is watched.
        if record.parts.contains(&Part::Apps) {
            let system = ["var/lib/pacman/local", "var/lib/flatpak/app"].map(|name| self.host.root().join(name));
            watch.folders.extend(system);
            watch.folders.insert(self.dirs.data.join("flatpak/app"));
        }
        files.extend(record.pictures.iter().map(|below| self.dirs.home.join(below)));
        files.extend([self.root.join(own::LIST), self.record_file(), self.link()]);
        if let Some(number) = self.current()? {
            let setup = self.folder(number);
            files.insert(setup.join("state"));
            files.extend(LAYERS.map(|owner| setup.join(format!("{owner}.toml"))));
        }
        files.extend([file::SETUP, file::LOCK].map(|name| record.path.join(name)));
        watch.folders.extend(gather::folders(self.disk, self.dirs, roots, WATCHED)?);
        Ok(watch)
    }

    pub fn folder_status(&self) -> Result<Status> {
        let Some(record) = self.folder_record()? else { return Ok(Status::default()) };
        let outside = self.changed(&record)?;
        let newer = match file::folder_head(self.disk, &record.path)? {
            Some(head) => release(&head.andromeda) > release(&self.host.version()?),
            None => false,
        };
        let error = if outside.is_empty() && !newer {
            None
        } else {
            match self.host.read(&record.path, record.writing && outside.is_empty()) {
                Err(error) => Some(problem(error)),
                Ok(setup) if newer && self.beyond_us(&setup)? => Some(problem(file::newer().into())),
                Ok(_) => None,
            }
        };
        let watch = self.watch(&record)?;
        Ok(Status { path: Some(record.path), parts: record.parts, outside, error, watch })
    }
}
