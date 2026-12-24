//! Apply, keep, undo, restore and recovery: the setup folders, and the one rename that switches between them.
//!
//! A change is prepared whole in `setups/<n>/`, committed by the `current` link (apply) or the state `Undoing` (undo),
//! and every step after the commit gives the same result when it runs again.

use crate::compare::{Difference, compare};
use crate::disk::{Below, Disk, Kind};
use crate::file::{Blob, Data, Head, Setup, Trees};
use crate::filter::{Inputs, Options, admit, secret};
use crate::folder::Imported;
use crate::gather::{self, Dirs, Owners, Pictures, sha256};
use crate::host::{Host, RETURN_AFTER};
use crate::plan::{
    self, Block, Change, Choice, CommandUnit, Forms, Here, HomeFile, Key, LAYERS, Local, Mode, OWNER_FILES, OwnChange,
    Plan, SETTINGS,
};
use crate::scopes::{Scopes, Seg, show_path};
use crate::state::{self, State};
use crate::steps::{self, Chosen, Event, Id, Steps, What};
use crate::{Fail, LeftOut, Part, Reason, apps, own};
use anyhow::{Context, Result};
use serde::{Deserialize, Serialize};
use serde_json::Value as Json;
use std::collections::{BTreeMap, BTreeSet};
use std::fs::File;
use std::io;
use std::path::{Path, PathBuf};
use std::time::Duration;
use toml::{Table, Value};

const LOCK_WAIT: Duration = Duration::from_secs(5);
/// Where the entries of your own files start.
const HOME: &str = "home/";
/// Times a plan is made again because a settings file changed while it was made.
const REPLANS: usize = 3;
const SPACE_RESERVE: u64 = 64 << 20;
/// A second failure of the compositor or the shell within this time undoes the setup.
const FAILURE_WINDOW: u64 = 5 * 60;
const KEPT: usize = 10;
const FOLDER: u32 = 0o700;
pub(crate) const PRIVATE: u32 = 0o600;
/// Links followed while the settings folders are searched for pictures still in use.
const MAX_SEARCH_DEPTH: usize = 8;

/// The `setup.json` of a folder.
#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct Record {
    pub name: String,
    pub applied: u64,
    pub parts: BTreeSet<String>,
    pub mode: Mode,
    pub previous: Option<u64>,
    pub timed: bool,
    /// Why a timed setup can lock the user out.
    pub because: BTreeSet<String>,
    pub deadline: Option<u64>,
    pub boot: Option<String>,
    pub from: Origin,
    /// Set when an undo starts, so that a resumed one does the same.
    pub keep_changes: bool,
    /// What an import of the kept folder read there, until keeping it has taken it as ours.
    pub folder: Option<Imported>,
    /// Set while keeping this setup still has steps of older ones to skip.
    #[serde(default)]
    pub older: bool,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "lowercase")]
pub enum Origin {
    /// The unit makes it `{"import": null}`, a table like the other variant.
    Import(()),
    /// The setup that was restored and when that one was applied; it may be pruned since.
    Restore { number: u64, applied: u64 },
}

/// One line of `own.json`: a file and its checksums before and after.
#[derive(Debug, Clone, Serialize, Deserialize)]
struct OwnFile {
    entry: String,
    old: Option<String>,
    new: Option<String>,
    /// For one of your own files: whether the owner may run it, before and after.
    exec: Option<(bool, bool)>,
    /// The folders that are there only for it.
    #[serde(default)]
    made: Vec<String>,
}

/// The text of each file by entry, and how your own ones among them stand.
type Stand = (BTreeMap<String, Option<Vec<u8>>>, BTreeMap<String, HomeFile>);

#[derive(Debug, Clone, PartialEq, Eq)]
pub enum Parts {
    /// What the file has, without commands, the system and this computer.
    Default,
    All,
    Named(BTreeSet<Part>),
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Apply {
    pub parts: Parts,
    pub commands: BTreeSet<(String, String)>,
    pub mode: Mode,
    pub dry_run: bool,
    pub no_return: bool,
    /// Where a dry run puts the pictures the setup's settings name.
    pub pictures: Option<PathBuf>,
}

impl Default for Apply {
    fn default() -> Apply {
        Apply {
            parts: Parts::Default,
            commands: BTreeSet::new(),
            mode: Mode::Replace,
            dry_run: false,
            no_return: false,
            pictures: None,
        }
    }
}

#[derive(Debug, Clone, Serialize)]
pub struct SetupName {
    pub name: String,
    pub created: Option<String>,
    pub andromeda: String,
}

#[derive(Debug, Clone, Copy, Default, PartialEq, Serialize)]
pub struct PartChanges {
    pub changes: usize,
    pub defaults: usize,
}

#[derive(Debug, Clone, Serialize)]
pub struct Changed {
    pub part: Part,
    pub owner: String,
    pub path: String,
    pub old: Option<Json>,
    pub new: Option<Json>,
}

/// What an import or a restore did, or would do.
#[derive(Debug, Clone, Default, Serialize)]
pub struct Report {
    /// The new setup; `None` when nothing changes.
    pub number: Option<u64>,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub setup: Option<SetupName>,
    pub parts: BTreeMap<Part, PartChanges>,
    pub changes: Vec<Changed>,
    pub commands: Vec<CommandUnit>,
    pub left_out: Vec<LeftOut>,
    pub not_applied: Vec<Difference>,
    /// Whether the setup goes back by itself unless it is kept.
    pub timed: bool,
    #[serde(skip)]
    pub because: BTreeSet<String>,
    pub edited: Vec<String>,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub pictures: Option<BTreeMap<String, String>>,
    /// With the apps part: every app of the setup, per list.
    #[serde(skip_serializing_if = "Option::is_none")]
    pub apps: Option<AppList>,
    /// After a restore: the apps that steps installed since, which stay.
    #[serde(skip_serializing_if = "BTreeSet::is_empty")]
    pub stays: BTreeSet<String>,
    /// After a restore that changes nothing: the waiting and failed steps it skipped.
    #[serde(skip_serializing_if = "is_zero")]
    pub skipped: usize,
}

#[allow(clippy::trivially_copy_pass_by_ref)]
fn is_zero(count: &usize) -> bool {
    *count == 0
}

pub type AppList = BTreeMap<&'static str, Vec<Named>>;

#[derive(Debug, Clone, PartialEq, Eq, Serialize)]
pub struct Named {
    pub name: String,
    pub missing: bool,
}

/// The steps of one setup.
#[derive(Debug, Clone, Serialize)]
pub struct StepList {
    pub number: u64,
    pub steps: Vec<steps::View>,
    /// The commands to copy for those that wait or failed.
    #[serde(skip)]
    pub lines: Vec<String>,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize)]
pub struct Since {
    pub file: String,
    /// `None` for a file that is not settings.
    pub path: Option<String>,
}

#[derive(Debug, Clone, Default, Serialize)]
pub struct Undone {
    /// The setup that was undone; `None` when there was nothing to do.
    pub number: Option<u64>,
    pub previous: Option<u64>,
    pub changed_since: Vec<Since>,
}

#[derive(Debug, Clone, Serialize)]
pub struct Listed {
    pub number: u64,
    pub name: String,
    pub applied: u64,
    pub parts: BTreeSet<String>,
    pub state: State,
    pub current: bool,
    pub timed: bool,
    #[serde(skip_serializing_if = "BTreeSet::is_empty")]
    pub because: BTreeSet<String>,
    pub from: Origin,
    pub deadline: Option<u64>,
    /// It has steps that are not over.
    #[serde(skip_serializing_if = "std::ops::Not::not")]
    pub pending: bool,
}

/// What stands on this computer before a change.
struct Now {
    owners: Owners,
    app_defaults: Trees,
    /// Every file the change may write, as it was before the owners were asked.
    own: BTreeMap<String, Option<Vec<u8>>>,
    /// How your own files among them stand.
    home: BTreeMap<String, HomeFile>,
    /// The layer files in use, per owner.
    layer_bytes: BTreeMap<&'static str, Vec<u8>>,
    layers: Trees,
    current: Option<u64>,
    /// The spelling of each shortcut of the compositor's settings file.
    chords: Forms,
}

/// How a change is to be carried out.
struct Meta {
    name: String,
    parts: BTreeSet<String>,
    mode: Mode,
    from: Origin,
    folder: Option<Imported>,
    dry_run: bool,
    no_return: bool,
    /// The parts the setup was exported with.
    exported: BTreeSet<Part>,
    /// What is left to do outside the settings files.
    steps: Steps,
}

enum Outcome {
    Done(Box<Report>),
    /// A settings file changed under the plan.
    Changed,
}

type Planner<'p> = dyn FnMut(Option<&Trees>) -> Result<Plan> + 'p;

/// What differs, and what of the setup came out otherwise.
type Review = (Vec<Changed>, Vec<Difference>);

pub(crate) fn refuse(code: &'static str, message: impl Into<String>, hint: &'static str) -> anyhow::Error {
    Fail::new(code, message, hint).into()
}

pub(crate) fn managed(path: &Path) -> anyhow::Error {
    let message = format!("{} cannot be written; another tool may manage it.", path.display());
    refuse("managed", message, "Make that file writable; nothing was changed.")
}

/// `$NAME` and `${NAME}` as the owners expand them in an include (`protocol/path_expand.h`).
fn expanded(text: &str) -> String {
    let value = |name: &str| std::env::var(name).unwrap_or_default();
    let in_name = |c: char| c.is_ascii_alphanumeric() || c == '_';
    let mut parts = text.split('$');
    let mut out = parts.next().unwrap_or_default().to_owned();
    for part in parts {
        if let Some((name, rest)) = part.strip_prefix('{').and_then(|inner| inner.split_once('}')) {
            out.push_str(&value(name));
            out.push_str(rest);
        } else if part.starts_with(|c: char| c.is_ascii_alphabetic() || c == '_') {
            let end = part.find(|c| !in_name(c)).unwrap_or(part.len());
            out.push_str(&value(&part[..end]));
            out.push_str(&part[end..]);
        } else {
            out.push('$');
            out.push_str(part);
        }
    }
    out
}

fn toml_bytes(table: &Table) -> Result<Vec<u8>> {
    Ok(toml::to_string(table).context("a setup layer cannot be written")?.into_bytes())
}

fn not_switched() -> anyhow::Error {
    refuse("not-switched", "No setup is waiting to be kept.", "andromeda-setup list shows the previous setups.")
}

/// The language and time zone steps as the list of changes shows them.
fn step_changes(steps: &Steps) -> impl Iterator<Item = Changed> {
    steps.all().iter().filter_map(|step| {
        let (old, new) = match step.what() {
            What::Language { old, new } | What::Timezone { old, new } => (old, new),
            What::Packages { .. } | What::Flatpak { .. } | What::ByHand { .. } => return None,
        };
        let (owner, path) = ("system".to_owned(), step.id().name().to_owned());
        let (old, new) = (old.clone().map(Json::from), Some(Json::from(new.clone())));
        Some(Changed { part: Part::System, owner, path, old, new })
    })
}

/// Why a change can leave a computer its user cannot work with; nothing when it cannot.
fn lock_out(change: &Changed) -> impl Iterator<Item = String> {
    let compositor = |start: &str| change.owner == "compositor" && change.path.starts_with(start);
    let why = [
        (compositor("output."), "display"),
        (compositor("input."), "input"),
        (change.owner == "shell" && change.path == "accessibility.ui_scale", "scale"),
        (change.part == Part::Machine, "machine"),
    ];
    why.into_iter().filter(|&(holds, _)| holds).map(|(_, name)| name.to_owned())
}

fn holds_secret(value: &Json) -> bool {
    match value {
        Json::String(text) => secret(text),
        Json::Array(array) => array.iter().any(holds_secret),
        Json::Object(object) => object.iter().any(|(key, value)| secret(key) || holds_secret(value)),
        _ => false,
    }
}

/// A value of this computer as a change list shows it: a password or key is not printed.
fn shown(value: Option<Json>) -> Option<Json> {
    value.map(|value| if holds_secret(&value) { Json::from("hidden") } else { value })
}

/// The settings files as they are read by their apps and by `compare`; `runs` are your own files the owner may run.
fn desktop(
    scopes: &Scopes,
    full: &Trees,
    app_defaults: &Trees,
    files: &BTreeMap<&str, Option<&[u8]>>,
    runs: &BTreeSet<&str>,
) -> Result<Setup> {
    let mut setup = Setup { head: Head { parts: Part::ALL.into(), ..Head::default() }, ..Setup::default() };
    setup.trees.clone_from(full);
    for app in scopes.apps() {
        let owner = format!("app.{app}");
        let entry = plan::app_file(app);
        let mut tree = app_defaults.get(&owner).cloned().unwrap_or_default();
        if let Some(text) = files.get(entry.as_str()) {
            plan::overlay(&mut tree, &plan::document(&entry, *text)?);
        }
        setup.trees.insert(owner, tree);
    }
    for (entry, bytes) in files {
        let name = format!("files/{entry}");
        if let Some(bytes) = bytes
            && scopes.file_part(&name).is_some()
        {
            let exec = runs.contains(entry);
            let blob = Blob { sha256: sha256(bytes), size: bytes.len() as u64, data: Data::Unread, exec };
            setup.files.insert(name, blob);
        }
    }
    Ok(setup)
}

/// The paths at which two settings documents differ.
fn differences(a: &Table, b: &Table, at: &mut Key, out: &mut Vec<Key>) {
    let keys: BTreeSet<&String> = a.keys().chain(b.keys()).collect();
    for key in keys {
        at.push(key.clone());
        match (a.get(key), b.get(key)) {
            (Some(Value::Table(a)), Some(Value::Table(b))) => differences(a, b, at, out),
            (a, b) if a != b => out.push(at.clone()),
            _ => {}
        }
        at.pop();
    }
}

/// The paths at which `b` differs from `a` by a choice of the user, not by a value its owner derives from another.
fn choices(scopes: &Scopes, entry: &str, a: &Table, b: &Table) -> Vec<Key> {
    let mut paths = Vec::new();
    differences(a, b, &mut Vec::new(), &mut paths);
    if let Some((owner, _)) = plan::OWNER_FILES.iter().find(|(_, file)| *file == entry) {
        paths.retain(|path| !scopes.derived(owner, path));
    }
    paths
}

fn value_at<'t>(table: &'t Table, path: &[String]) -> Option<&'t Value> {
    let (leaf, folders) = path.split_last()?;
    let mut table = table;
    for key in folders {
        table = table.get(key)?.as_table()?;
    }
    table.get(leaf)
}

fn put(table: &mut Table, path: &[String], value: Option<&Value>) {
    let Some((first, rest)) = path.split_first() else { return };
    if rest.is_empty() {
        match value {
            Some(value) => drop(table.insert(first.clone(), value.clone())),
            None => drop(table.remove(first)),
        }
        return;
    }
    if value.is_some() && !table.get(first).is_some_and(Value::is_table) {
        table.insert(first.clone(), Value::Table(Table::new()));
    }
    let Some(Value::Table(inner)) = table.get_mut(first) else { return };
    put(inner, rest, value);
    if value.is_none() && inner.is_empty() {
        table.remove(first);
    }
}

/// Files in the order of their names, turned around: the shell's come before the compositor's, so that a scheme the
/// compositor tells of is never newer than the theme mode the shell can read.
fn shell_first<I: DoubleEndedIterator>(files: I) -> std::iter::Rev<I> {
    files.rev()
}

/// Whether a file holds settings of ours, which are compared and merged key by key. Your own files are not looked
/// into.
fn is_settings(entry: &str) -> bool {
    !entry.starts_with(HOME) && Path::new(entry).extension().is_some_and(|extension| extension == "toml")
}

/// The file an undo gives when the changes made since the import are kept: `old` with them on top. Running it again
/// on its own result gives the same bytes.
fn with_changes(
    scopes: &Scopes,
    entry: &str,
    old: Option<&[u8]>,
    new: Option<&[u8]>,
    current: Option<&[u8]>,
) -> Result<Option<Vec<u8>>> {
    if current == new {
        return Ok(old.map(<[u8]>::to_vec));
    }
    let documents = (is_settings(entry))
        .then(|| (plan::document(entry, old), plan::document(entry, new), plan::document(entry, current)));
    let Some((Ok(before), Ok(installed), Ok(now))) = documents else { return Ok(current.map(<[u8]>::to_vec)) };
    let changed = choices(scopes, entry, &installed, &now);
    let mut out = before.clone();
    for path in changed {
        put(&mut out, &path, value_at(&now, &path));
    }
    if out == now {
        return Ok(current.map(<[u8]>::to_vec));
    }
    plan::rewrite(old.or(current), &before, &out)
}

/// The setup folders of this user.
pub struct Setups<'a> {
    pub(crate) scopes: &'a Scopes,
    pub(crate) dirs: &'a Dirs,
    pub(crate) disk: &'a Disk,
    pub(crate) host: &'a dyn Host,
    pub(crate) root: PathBuf,
}

impl<'a> Setups<'a> {
    pub fn new(scopes: &'a Scopes, dirs: &'a Dirs, disk: &'a Disk, host: &'a dyn Host) -> Setups<'a> {
        let root = dirs.state.join("andromeda/setups");
        Setups { scopes, dirs, disk, host, root }
    }

    pub(crate) fn folder(&self, number: u64) -> PathBuf {
        self.root.join(number.to_string())
    }

    pub(crate) fn link(&self) -> PathBuf {
        self.root.join("current")
    }

    fn images(&self) -> PathBuf {
        self.root.join("images")
    }

    /// The numbers of the setup folders, in rising order.
    fn numbers(&self) -> Result<Vec<u64>> {
        let mut numbers: Vec<u64> = self.disk.list(&self.root)?.iter().filter_map(|name| name.parse().ok()).collect();
        numbers.sort_unstable();
        Ok(numbers)
    }

    pub(crate) fn current(&self) -> Result<Option<u64>> {
        let target = self.disk.link_target(&self.link())?;
        Ok(target.and_then(|target| target.to_str()?.parse().ok()))
    }

    pub(crate) fn state(&self, number: u64) -> Result<Option<State>> {
        state::read(self.disk, &self.folder(number))
    }

    fn transition(&self, number: u64, to: State) -> Result<()> {
        state::transition(self.disk, &self.folder(number), to)
    }

    fn damaged(&self, number: u64) -> anyhow::Error {
        let message = format!("{} is damaged.", self.folder(number).display());
        refuse("damaged-setup", message, "Remove that folder.")
    }

    fn json<T: for<'de> Deserialize<'de>>(&self, number: u64, name: &str) -> Result<T> {
        let bytes = self.disk.read(&self.folder(number).join(name))?.ok_or_else(|| self.damaged(number))?;
        serde_json::from_slice(&bytes).map_err(|_| self.damaged(number))
    }

    fn record(&self, number: u64) -> Result<Record> {
        self.json(number, "setup.json")
    }

    fn own_files(&self, number: u64) -> Result<Vec<OwnFile>> {
        self.json(number, "own.json")
    }

    fn write_json<T: Serialize>(&self, number: u64, name: &str, value: &T) -> Result<()> {
        let bytes = serde_json::to_vec(value)?;
        self.disk.replace(&self.folder(number).join(name), &bytes, PRIVATE)?;
        Ok(())
    }

    /// The copy of an own file a setup folder holds under `new` or `old`; its checksum says whether there is one.
    fn stored(&self, number: u64, side: &str, entry: &str, checksum: Option<&String>) -> Result<Option<Vec<u8>>> {
        if checksum.is_none() {
            return Ok(None);
        }
        let bytes = self.disk.read(&self.folder(number).join(side).join(entry))?;
        bytes.filter(|bytes| checksum == Some(&sha256(bytes))).map(Some).ok_or_else(|| self.damaged(number))
    }

    fn path(&self, entry: &str) -> Result<PathBuf> {
        self.dirs.entry(entry).with_context(|| format!("{entry} is no file of ours"))
    }

    /// The file behind `path` and what stands there. A file where a folder should be is not ours to replace.
    fn behind(&self, path: &Path) -> Result<(PathBuf, Option<Kind>)> {
        let found = self.disk.real(path).and_then(|real| Ok((self.disk.kind(&real)?, real)));
        match found {
            Ok((kind, real)) => Ok((real, kind)),
            Err(e) if e.kind() == io::ErrorKind::NotADirectory => Err(managed(path)),
            Err(e) => Err(e.into()),
        }
    }

    /// One of your own files, never through a link, and its text.
    fn home_file(&self, relative: &str) -> Result<(Option<Vec<u8>>, HomeFile)> {
        let blocked = |why| (None, HomeFile { exists: true, blocked: Some(why), ..HomeFile::default() });
        Ok(match self.disk.below(&self.dirs.home, relative)? {
            Below::Link => blocked(Block::Left(Reason::Link)),
            Below::Special => blocked(Block::Left(Reason::Special)),
            Below::Blocked(path) => blocked(Block::Managed(path)),
            Below::Free { exists: false, missing } => (None, HomeFile { missing, ..HomeFile::default() }),
            Below::Free { exists: true, missing } => {
                let path = self.dirs.home.join(relative);
                match self.disk.read(&path) {
                    Ok(bytes) => {
                        let exec = self.disk.executable(&path)?;
                        (bytes, HomeFile { exists: true, exec, missing, blocked: None })
                    }
                    Err(e) if e.kind() == io::ErrorKind::PermissionDenied => blocked(Block::Left(Reason::Unreadable)),
                    Err(e) => return Err(e.into()),
                }
            }
        })
    }

    /// What stands at each entry now. Your own files in a place that never travels are blocked.
    fn stand<'e>(&self, entries: impl IntoIterator<Item = &'e String>) -> Result<Stand> {
        let (mut texts, mut home) = Stand::default();
        let mut check = None;
        for entry in entries {
            let Some(relative) = entry.strip_prefix(HOME) else {
                texts.insert(entry.clone(), self.own_text(entry)?);
                continue;
            };
            let check = match &check {
                Some(check) => check,
                None => check.insert(own::Check::new(self.disk, self.dirs)?),
            };
            let (mut text, mut file) = self.home_file(relative)?;
            if check.private(self.disk, relative)? {
                text = None;
                file.blocked = Some(Block::Left(Reason::Private));
            }
            texts.insert(entry.clone(), text);
            home.insert(entry.clone(), file);
        }
        Ok((texts, home))
    }

    /// The text of an own file; `None` when there is none. A settings file is read through a link, one of your own
    /// never.
    fn own_text(&self, entry: &str) -> Result<Option<Vec<u8>>> {
        if let Some(relative) = entry.strip_prefix(HOME) {
            return Ok(self.home_file(relative)?.0);
        }
        let path = self.path(entry)?;
        match self.behind(&path)? {
            (_, None) => Ok(None),
            (real, Some(Kind::File)) => Ok(self.disk.read(&real)?),
            (_, Some(Kind::Folder | Kind::Other)) => Err(managed(&path)),
        }
    }

    /// Makes the file at `entry` hold `wanted`, or be absent. `false`: a link is in the way of one of your own.
    fn put_file(&self, entry: &str, wanted: Option<&[u8]>, exec: Option<bool>, made: &[String]) -> Result<bool> {
        let Some(relative) = entry.strip_prefix(HOME) else {
            self.disk.install(&self.path(entry)?, wanted)?;
            return Ok(true);
        };
        let wanted = wanted.map(|bytes| (bytes, exec == Some(true)));
        Ok(self.disk.install_own(&self.dirs.home, relative, wanted, made)?)
    }

    pub(crate) fn lock(&self) -> Result<File> {
        if let Some(state) = self.root.parent() {
            self.disk.make_folders(state, 0o755)?;
        }
        self.disk.make_folders(&self.root, FOLDER)?;
        let lock = self.disk.lock(&self.root.join("lock"), LOCK_WAIT)?;
        lock.ok_or_else(|| refuse("lock", "Another setup change is running.", "Try again when it has finished."))
    }

    /// The connected screens, as the compositor names them.
    fn screens(&self) -> Result<Vec<String>> {
        let drm = self.host.drm();
        let mut connected = Vec::new();
        for name in self.disk.list(drm)? {
            let connector = name.strip_prefix("card").and_then(|rest| rest.split_once('-'));
            let Some((_, connector)) = connector else { continue };
            let status = self.disk.read(&drm.join(&name).join("status"))?.unwrap_or_default();
            if status.trim_ascii() == b"connected" {
                connected.push(connector.to_owned());
            }
        }
        Ok(connected)
    }

    fn now(&self, entries: &BTreeSet<String>) -> Result<Now> {
        let (own, home) = self.stand(entries)?;
        let owners = self.host.owners(None)?;
        let current = self.current()?;
        let (mut layer_bytes, mut layers) = (BTreeMap::new(), Trees::new());
        for owner in LAYERS {
            let Some(number) = current else { continue };
            let file = self.folder(number).join(format!("{owner}.toml"));
            let Some(bytes) = self.disk.read(&file)? else { continue };
            layers.insert(owner.to_owned(), plan::document(&file.display().to_string(), Some(&bytes))?);
            layer_bytes.insert(owner, bytes);
        }
        let (app_defaults, _) = gather::app_defaults(self.dirs, self.scopes);
        let settings = own.get(SETTINGS).and_then(Option::as_deref);
        // A settings file that cannot be read is the plan's to refuse: a restore replaces it as it is.
        let settings = plan::document(SETTINGS, settings).unwrap_or_default();
        let chords = plan::forms(plan::keybinds(Some(&settings)), |keys| self.host.chords(keys))?;
        Ok(Now { owners, app_defaults, own, home, layer_bytes, layers, current, chords })
    }

    /// This version's defaults as an export of `exported` parts would write them, with the screens still named by
    /// connector.
    fn defaults(&self, full: &Trees, app_defaults: &Trees, exported: &BTreeSet<Part>) -> Trees {
        let inputs = Inputs { merged: full.clone(), ..Inputs::default() };
        let options = Options { parts: exported.clone(), name: String::new(), created: None };
        let (setup, _) = admit(self.scopes, &inputs, &options, &mut Pictures::new(&self.dirs.home));
        let mut defaults = setup.trees;
        defaults.extend(app_defaults.clone());
        defaults
    }

    /// Refusals that come before the first write.
    fn check(&self, plan: &Plan) -> Result<()> {
        let mut bytes: u64 = plan.images.values().map(|image| image.len() as u64).sum();
        for layer in plan.layers.values() {
            bytes += toml_bytes(layer)?.len() as u64;
        }
        for (entry, change) in &plan.files {
            bytes += [&change.old, &change.new].into_iter().flatten().map(|side| side.len() as u64).sum::<u64>();
            if change.unchanged() {
                continue;
            }
            let path = self.path(entry)?;
            let (real, kind) = self.behind(&path)?;
            if kind.is_some() && !self.disk.writable(&real)? {
                return Err(managed(&path));
            }
            // The nearest folder that exists takes the new file or the folders for it.
            for folder in real.ancestors().skip(1) {
                match self.behind(folder)? {
                    (_, None) => {}
                    (above, Some(Kind::Folder)) if self.disk.writable(&above)? => break,
                    (_, Some(_)) => return Err(managed(&path)),
                }
            }
        }
        let needed = bytes.saturating_mul(2).saturating_add(SPACE_RESERVE);
        if self.host.free_bytes(&self.root)? < needed {
            return Err(refuse("no-space", "There is not enough free space.", "Free some space; nothing was changed."));
        }
        Ok(())
    }

    fn write_copy(&self, folder: &Path, entry: &str, bytes: &[u8]) -> Result<()> {
        let file = folder.join(entry);
        if let Some(parent) = file.parent() {
            self.disk.make_folders(parent, FOLDER)?;
        }
        self.disk.write(&file, bytes, PRIVATE)?;
        Ok(())
    }

    fn write_folder(&self, number: u64, now: &Now, plan: &Plan) -> Result<()> {
        let folder = self.folder(number);
        self.disk.make_folders(&folder, FOLDER)?;
        for (owner, layer) in &plan.layers {
            self.write_copy(&folder, &format!("{owner}.toml"), &toml_bytes(layer)?)?;
        }
        for (owner, bytes) in &now.layer_bytes {
            self.write_copy(&folder, &format!("old/layer/{owner}.toml"), bytes)?;
        }
        let mut own = Vec::new();
        for (entry, change) in &plan.files {
            for (side, bytes) in [("new", &change.new), ("old", &change.old)] {
                if let Some(bytes) = bytes {
                    self.write_copy(&folder.join(side), entry, bytes)?;
                }
            }
            let checksum = |side: &Option<Vec<u8>>| side.as_deref().map(sha256);
            own.push(OwnFile {
                entry: entry.clone(),
                old: checksum(&change.old),
                new: checksum(&change.new),
                exec: change.own.as_ref().map(|own| own.exec),
                made: change.own.as_ref().map(|own| own.made.clone()).unwrap_or_default(),
            });
        }
        let own = serde_json::to_vec(&own)?;
        self.disk.write(&folder.join("own.json"), &own, PRIVATE)?;
        Ok(())
    }

    fn write_images(&self, plan: &Plan) -> Result<()> {
        if plan.images.is_empty() {
            return Ok(());
        }
        let folder = self.images();
        self.disk.make_folders(&folder, FOLDER)?;
        for (name, bytes) in &plan.images {
            let file = folder.join(name);
            // The name is the content's checksum: a file of that name already holds it.
            if self.disk.kind(&file)?.is_none() {
                self.disk.replace(&file, bytes, PRIVATE)?;
            }
        }
        Ok(())
    }

    /// The state goes first, so that a folder half removed counts as unfinished.
    fn delete(&self, number: u64) -> Result<()> {
        let folder = self.folder(number);
        self.disk.remove_synced(&folder.join("state"))?;
        self.disk.remove_tree(&folder)?;
        Ok(())
    }

    fn trial(&self, number: u64) -> Result<Owners> {
        self.host.owners(Some(&self.folder(number))).map_err(|error| {
            let message = format!("The setup does not load here: {error:#}");
            refuse("trial", message, "Nothing was changed.")
        })
    }

    /// What differs between the desktop before and with the setup, and what of the setup came out otherwise.
    fn review(&self, now: &Now, plan: &Plan, trial: &Owners) -> Result<Review> {
        let before: BTreeMap<&str, Option<&[u8]>> =
            now.own.iter().map(|(entry, text)| (entry.as_str(), text.as_deref())).collect();
        let mut after = before.clone();
        after.extend(plan.files.iter().map(|(entry, change)| (entry.as_str(), change.new.as_deref())));
        let ran: BTreeSet<&str> =
            now.home.iter().filter(|(_, file)| file.exec).map(|(entry, _)| entry.as_str()).collect();
        let mut runs = ran.clone();
        for (entry, own) in plan.files.iter().filter_map(|(entry, change)| Some((entry, change.own.as_ref()?))) {
            if own.exec.1 {
                runs.insert(entry);
            } else {
                runs.remove(entry.as_str());
            }
        }
        // The shell's full form leaves out some values in use, such as the wallpaper; its merged form names them.
        let in_effect = |owners: &Owners| plan::effective(&owners.full, &owners.merged);
        let before = desktop(self.scopes, &in_effect(&now.owners), &now.app_defaults, &before, &ran)?;
        let after = desktop(self.scopes, &in_effect(trial), &now.app_defaults, &after, &runs)?;
        let changes = compare(self.scopes, &after, &before)
            .differences()
            .map(|(part, d)| {
                let (owner, path) = (d.owner.clone(), d.path.clone());
                Changed { part, owner, path, old: shown(d.here.clone()), new: shown(d.file.clone()) }
            })
            .collect();
        let expected = Setup {
            head: Head { parts: Part::ALL.into(), ..Head::default() },
            trees: plan.set.clone(),
            ..Setup::default()
        };
        let came = Setup { trees: after.trees, ..Setup::default() };
        let not_applied = compare(self.scopes, &expected, &came)
            .differences()
            .filter(|(_, d)| d.file.is_some())
            .map(|(_, d)| Difference { here: shown(d.here.clone()), ..d.clone() })
            .collect();
        Ok((changes, not_applied))
    }

    fn report(plan: &Plan, meta: &Meta, (changes, not_applied): Review) -> Report {
        let mut parts: BTreeMap<Part, PartChanges> = meta
            .parts
            .iter()
            .filter_map(|name| Part::from_name(name))
            .map(|part| (part, PartChanges::default()))
            .collect();
        let mut changes = changes;
        changes.extend(step_changes(&meta.steps));
        changes.sort_by_key(|change| change.part);
        let mut because: BTreeSet<String> = changes.iter().flat_map(lock_out).collect();
        because.retain(|_| !meta.no_return);
        for change in &changes {
            parts.entry(change.part).or_default().changes += 1;
        }
        for (part, count) in &plan.defaults {
            parts.entry(*part).or_default().defaults += count;
        }
        Report {
            parts,
            changes,
            commands: plan.commands.clone(),
            left_out: plan.left_out.clone(),
            not_applied,
            timed: !because.is_empty(),
            because,
            ..Report::default()
        }
    }

    fn unchanged(now: &Now, plan: &Plan) -> bool {
        plan.layers.iter().all(|(owner, layer)| plan::same_layer(now.layers.get(owner), Some(layer)))
            && plan.files.values().all(Change::unchanged)
    }

    /// Prepares setup `number`, tries it and switches to it.
    fn transaction(&self, number: u64, now: &Now, planner: &mut Planner<'_>, meta: &Meta) -> Result<Outcome> {
        let mut plan = planner(None)?;
        self.check(&plan)?;
        self.write_folder(number, now, &plan)?;
        if !meta.dry_run {
            self.write_images(&plan)?;
        }
        let mut trial = self.trial(number)?;
        let second = planner(Some(&self.defaults(&trial.full, &now.app_defaults, &meta.exported)))?;
        if second != plan {
            plan = second;
            self.check(&plan)?;
            self.delete(number)?;
            self.write_folder(number, now, &plan)?;
            if !meta.dry_run {
                self.write_images(&plan)?;
            }
            trial = self.trial(number)?;
        }
        let mut report = Self::report(&plan, meta, self.review(now, &plan, &trial)?);
        let unchanged = Self::unchanged(now, &plan) && meta.steps.is_empty();
        report.number = (!unchanged).then_some(number);
        if unchanged || meta.dry_run {
            report.timed &= !unchanged;
            self.delete(number)?;
            return Ok(Outcome::Done(Box::new(report)));
        }

        let applied = self.host.now();
        let record = Record {
            name: meta.name.clone(),
            applied,
            parts: meta.parts.clone(),
            mode: meta.mode,
            previous: now.current,
            timed: report.timed,
            because: report.because.clone(),
            deadline: report.timed.then(|| applied + RETURN_AFTER),
            boot: report.timed.then(|| self.host.boot_id()).transpose()?,
            from: meta.from,
            keep_changes: false,
            folder: meta.folder.clone(),
            older: match meta.from {
                Origin::Restore { .. } => true,
                Origin::Import(()) => [Id::Language, Id::Timezone].iter().any(|&id| meta.steps.get(id).is_some()),
            },
        };
        self.write_json(number, "setup.json", &record)?;
        self.disk.sync_filesystem(&self.root)?;
        self.transition(number, State::Staged)?;
        steps::create(self.disk, &self.folder(number), &meta.steps)?;
        // A stopped run may have left a timer of this number.
        self.host.stop_return(number)?;
        if record.timed {
            self.host.start_return(number).map_err(|error| {
                let message = format!("The automatic return cannot be set up: {error:#}");
                refuse("no-timer", message, "Nothing was changed. --no-return applies without it.")
            })?;
        }
        match self.commit(number, now) {
            Ok(true) => {}
            Ok(false) => {
                self.host.stop_return(number)?;
                self.delete(number)?;
                return Ok(Outcome::Changed);
            }
            Err(error) => {
                // The rename may have happened before what failed.
                if matches!(self.current(), Ok(current) if current != Some(number)) {
                    self.disarm(number);
                    return Err(error);
                }
                return Err(self.go_back(number, error));
            }
        }
        if let Err(error) = self.install_new(number, &plan) {
            return Err(self.go_back(number, error));
        }
        // The change is complete: what of this fails, `recover` finishes.
        if let Some(previous) = now.current {
            let _ = self.supersede(previous);
        }
        Ok(Outcome::Done(Box::new(report)))
    }

    /// Switches to setup `number`, unless a settings file changed since `now` was read.
    fn commit(&self, number: u64, now: &Now) -> Result<bool> {
        let (own, home) = self.stand(now.own.keys())?;
        if own != now.own || home != now.home {
            return Ok(false);
        }
        self.disk.link(&number.to_string(), &self.link())?;
        Ok(true)
    }

    fn install_new(&self, number: u64, plan: &Plan) -> Result<()> {
        for (entry, change) in shell_first(plan.files.iter()).filter(|(_, change)| !change.unchanged()) {
            let (exec, made) = match &change.own {
                Some(own) => (Some(own.exec.1), own.made.as_slice()),
                None => (None, [].as_slice()),
            };
            anyhow::ensure!(
                self.put_file(entry, change.new.as_deref(), exec, made)?,
                "{entry} cannot be written: a link is in the way"
            );
        }
        self.transition(number, State::Switched)
    }

    /// Undoes a switch that failed part way; returns what to report.
    fn go_back(&self, number: u64, error: anyhow::Error) -> anyhow::Error {
        if self.start_undo(number, false).is_ok() {
            return error;
        }
        let message = "The change could not be finished. It is completed at the next start.";
        refuse("unfinished", message, "andromeda-setup recover completes it now.")
    }

    /// The setup that waited before this one waits no longer.
    fn supersede(&self, number: u64) -> Result<()> {
        if self.state(number)? == Some(State::Switched) {
            self.kept(number)?;
        }
        Ok(())
    }

    /// A waiting setup is kept, by the user or because another replaced it.
    fn kept(&self, number: u64) -> Result<()> {
        self.transition(number, State::Kept)?;
        self.disarm(number);
        self.skip_older(number)?;
        self.take_imported(number)
    }

    /// Skips what keeping setup `number` makes stale: after a restore every open step of the setups it went back over,
    /// after an import the older steps for the language and time zone it sets itself. It can run again after being
    /// stopped.
    fn skip_older(&self, number: u64) -> Result<()> {
        let mut record = self.record(number)?;
        if !record.older {
            return Ok(());
        }
        let boot = self.host.boot_id()?;
        let (from, ids) = match record.from {
            Origin::Restore { number: restored, .. } => (restored, Id::ALL.to_vec()),
            Origin::Import(()) => {
                let own = steps::read(self.disk, &self.folder(number), &boot)?;
                (0, [Id::Language, Id::Timezone].into_iter().filter(|&id| own.get(id).is_some()).collect())
            }
        };
        for older in self.numbers()?.into_iter().filter(|older| (from..number).contains(older)) {
            if self.state(older)? == Some(State::Kept) {
                steps::skip(self.disk, &self.folder(older), &ids, &boot)?;
            }
        }
        record.older = false;
        self.write_json(number, "setup.json", &record)
    }

    /// A kept import of the kept folder makes what it read there ours. It can run again after being stopped.
    fn take_imported(&self, number: u64) -> Result<()> {
        let mut record = self.record(number)?;
        let Some(imported) = record.folder.take() else { return Ok(()) };
        self.folder_adopt(imported)?;
        self.write_json(number, "setup.json", &record)
    }

    /// An import of the kept folder that changes nothing: what it read is ours at once. While a setup waits, this
    /// desktop is as the folder only if that one is kept, so it takes it then.
    fn take_unchanged(&self, imported: &Imported) -> Result<()> {
        if let Some(number) = self.current()?
            && self.state(number)? == Some(State::Switched)
        {
            let mut record = self.record(number)?;
            record.folder = Some(imported.clone());
            return self.write_json(number, "setup.json", &record);
        }
        self.folder_adopt(imported.clone())
    }

    /// Stops the timer of a setup that no longer needs it. One that cannot be stopped does nothing when it fires:
    /// `--if-not-kept` finds its setup not waiting.
    fn disarm(&self, number: u64) {
        let _ = self.host.stop_return(number);
    }

    /// Pruning after a change that is made: what is not removed now is removed after the next one.
    fn tidy(&self) {
        let _ = self.prune();
    }

    /// Runs `transaction` until it holds, and clears away what a failed one leaves before the switch.
    fn change(
        &self,
        entries: &BTreeSet<String>,
        meta: &Meta,
        planner: &mut dyn FnMut(&Now, Option<&Trees>) -> Result<Plan>,
    ) -> Result<Report> {
        for _ in 0..=REPLANS {
            let now = self.now(entries)?;
            let number = self.numbers()?.last().copied().unwrap_or(0) + 1;
            let mut planner = |defaults: Option<&Trees>| planner(&now, defaults);
            match self.transaction(number, &now, &mut planner, meta) {
                Ok(Outcome::Done(report)) => return Ok(*report),
                Ok(Outcome::Changed) => {}
                Err(error) => {
                    // What never switched leaves no folder; `recover` removes one this cannot.
                    if matches!(self.current(), Ok(current) if current != Some(number))
                        && matches!(self.state(number), Ok(None | Some(State::Staged)))
                    {
                        let _ = self.delete(number);
                    }
                    return Err(error);
                }
            }
        }
        Err(refuse("busy", "The settings kept changing while the setup was prepared.", "Try again."))
    }

    fn chosen(file: &Setup, parts: &Parts) -> Result<BTreeSet<Part>> {
        let held = &file.head.parts;
        Ok(match parts {
            Parts::Default => held.iter().copied().filter(|part| Part::DEFAULT.contains(part)).collect(),
            Parts::All => held.clone(),
            Parts::Named(named) => {
                if let Some(part) = named.iter().find(|part| !held.contains(part)) {
                    return Err(Fail::usage(format!("The setup has no {} part.", part.name())).into());
                }
                named.clone()
            }
        })
    }

    fn entries(&self, file: &Setup) -> BTreeSet<String> {
        let mut entries: BTreeSet<String> = OWNER_FILES.iter().map(|(_, entry)| (*entry).to_owned()).collect();
        entries.extend(self.scopes.apps().map(plan::app_file));
        let exact = self.scopes.files.iter().filter(|rule| !rule.folder && rule.part.is_some());
        entries.extend(exact.map(|rule| format!("{}/{}", rule.root.name(), rule.path)));
        let held = file.files.keys().filter_map(|name| name.strip_prefix("files/"));
        entries.extend(held.map(str::to_owned));
        entries
    }

    fn write_pictures(&self, file: &Setup, folder: &Path) -> Result<BTreeMap<String, String>> {
        let empty = self.disk.kind(folder)? == Some(Kind::Folder) && self.disk.list(folder)?.is_empty();
        if !empty {
            return Err(Fail::usage(format!("{} is not an empty folder.", folder.display())).into());
        }
        let (names, files) = plan::named_pictures(self.scopes, file, &self.dirs.home)?;
        for (name, bytes) in files {
            self.disk.write(&folder.join(name), &bytes, PRIVATE)?;
        }
        Ok(names)
    }

    /// What `file` asks for outside the settings files with `parts`: the steps to take here, the values this computer
    /// does not know, and with the apps part every app of the file.
    fn outside(&self, file: &Setup, parts: &BTreeSet<Part>) -> Result<(Steps, Vec<LeftOut>, Option<AppList>)> {
        let chosen = Chosen { apps: parts.contains(&Part::Apps), system: parts.contains(&Part::System) };
        let asked = gather::asked(self.host, file, chosen)?;
        let list = chosen.apps.then(|| {
            let missing = apps::missing(&asked.wanted.apps, &asked.apps);
            let lists = asked.wanted.apps.lists().into_iter().zip(missing.lists());
            lists
                .map(|((key, names), (_, absent))| {
                    let named = |name: &String| Named { name: name.clone(), missing: absent.contains(name) };
                    (key, names.iter().map(named).collect())
                })
                .collect()
        });
        Ok((asked.steps(chosen), asked.unknown, list))
    }

    /// Applies the setup at `path`.
    pub fn apply(&self, path: &Path, options: &Apply) -> Result<Report> {
        let _lock = self.lock()?;
        self.recover_held(true)?;
        let mut file = self.host.read(path, false)?;
        let forms = plan::forms(plan::shortcuts(&file), |keys| self.host.chords(keys))?;
        plan::respell(&mut file, &forms);
        let choice = Choice {
            parts: Self::chosen(&file, &options.parts)?,
            commands: options.commands.clone(),
            mode: options.mode,
        };
        if !choice.commands.is_empty() {
            let known = plan::command_names(self.scopes, &file, &self.dirs.home)?;
            if let Some((owner, path)) = choice.commands.iter().find(|name| !known.contains(*name)) {
                return Err(Fail::usage(format!("The setup has no command {owner}:{path}.")).into());
            }
        }
        let (steps, unknown, apps) = self.outside(&file, &choice.parts)?;
        let screens = self.screens()?;
        let images = self.images();
        let local = Local { home: &self.dirs.home, images: &images, screens: &screens };
        let meta = Meta {
            steps,
            name: file.head.name.clone(),
            parts: choice.parts.iter().map(|part| part.name().to_owned()).collect(),
            mode: choice.mode,
            from: Origin::Import(()),
            folder: self.imported(path, &file)?,
            dry_run: options.dry_run,
            no_return: options.no_return,
            exported: file.head.parts.clone(),
        };
        let pictures = options.pictures.as_ref().map(|folder| self.write_pictures(&file, folder)).transpose()?;
        let mut report = self.change(&self.entries(&file), &meta, &mut |now, defaults| {
            let here = Here {
                merged: &now.owners.merged,
                layers: &now.layers,
                own: &now.own,
                home: &now.home,
                chords: &now.chords,
            };
            plan::plan(self.scopes, &file, &choice, &here, &local, defaults)
        })?;
        if report.number.is_none()
            && !options.dry_run
            && let Some(imported) = &meta.folder
        {
            self.take_unchanged(imported)?;
        }
        report.setup = Some(SetupName {
            name: file.head.name.clone(),
            created: file.head.created.map(|created| created.to_string()),
            andromeda: file.head.andromeda.clone(),
        });
        report.edited.clone_from(&file.edited);
        report.pictures = pictures;
        report.apps = apps;
        report.left_out.extend(unknown);
        report.left_out.sort();
        Ok(report)
    }

    /// Goes back to what stood before setup `number`, as a change that can itself be undone.
    pub fn restore(&self, number: u64) -> Result<Report> {
        let _lock = self.lock()?;
        self.recover_held(true)?;
        if !matches!(self.state(number)?, Some(State::Kept | State::Switched)) {
            return Err(Fail::not_found(format!("There is no previous setup {number}.")).into());
        }
        let record = self.record(number)?;
        let folder = self.folder(number);
        let mut layers = Trees::new();
        for owner in LAYERS {
            let file = folder.join(format!("old/layer/{owner}.toml"));
            let bytes = self.disk.read(&file)?;
            layers.insert(owner.to_owned(), plan::document(&file.display().to_string(), bytes.as_deref())?);
        }
        // A later setup may have changed files this one did not: the oldest copy of each stood before this one.
        let mut files = BTreeMap::new();
        for other in self.numbers()?.into_iter().filter(|&other| other >= number) {
            if !matches!(self.state(other)?, Some(State::Kept | State::Switched)) {
                continue;
            }
            for own in self.own_files(other)? {
                if !files.contains_key(&own.entry) {
                    let bytes = self.stored(other, "old", &own.entry, own.old.as_ref())?;
                    files.insert(own.entry.clone(), (bytes, own));
                }
            }
        }
        let entries: BTreeSet<String> = files.keys().cloned().collect();
        // Only a kept setup has ever run a step.
        let boot = self.host.boot_id()?;
        let mut later = Vec::new();
        for other in self.numbers()?.into_iter().filter(|&other| other >= number) {
            if self.state(other)? == Some(State::Kept) {
                later.push(steps::read(self.disk, &self.folder(other), &boot)?);
            }
        }
        let here = if later.iter().all(Steps::is_empty) {
            steps::System::default()
        } else {
            steps::System::read(self.host.root())?.0
        };
        let meta = Meta {
            steps: steps::back(&later, &here),
            name: record.name,
            parts: record.parts,
            mode: record.mode,
            from: Origin::Restore { number, applied: record.applied },
            folder: None,
            dry_run: false,
            no_return: false,
            // A restore reads no setup, so no default is compared.
            exported: BTreeSet::new(),
        };
        let owner_files: BTreeSet<&str> = OWNER_FILES.iter().map(|(_, entry)| *entry).collect();
        let mut report = self.change(&entries, &meta, &mut |now, _| {
            let (mut changes, mut left_out) = (BTreeMap::new(), Vec::new());
            for (entry, (bytes, before)) in &files {
                let own = match now.home.get(entry) {
                    None => None,
                    Some(file) => match &file.blocked {
                        Some(Block::Left(reason)) => {
                            let path = format!("files/{entry}");
                            left_out.push(LeftOut { owner: "files".to_owned(), path, reason: *reason });
                            continue;
                        }
                        Some(Block::Managed(path)) => return Err(managed(path)),
                        None => {
                            // A file that goes takes the folders that came with it; one that comes makes its own.
                            let made = if bytes.is_none() { &before.made } else { &file.missing };
                            let exec = before.exec.is_some_and(|(old, _)| old);
                            Some(OwnChange { exec: (file.exec, exec), made: made.clone() })
                        }
                    },
                };
                let old = now.own.get(entry).cloned().flatten();
                let change = Change { old, new: bytes.clone(), own };
                if owner_files.contains(entry.as_str()) || !change.unchanged() {
                    changes.insert(entry.clone(), change);
                }
            }
            Ok(Plan {
                layers: layers.clone(),
                files: changes,
                images: BTreeMap::new(),
                set: Trees::new(),
                left_out,
                commands: Vec::new(),
                defaults: BTreeMap::new(),
            })
        })?;
        report.stays = steps::stays(&later);
        // Nothing else goes back, so what would still bring the computer to those setups is dropped here.
        if report.number.is_none() {
            report.skipped = self.skip_from(number)?;
        }
        self.tidy();
        Ok(report)
    }

    /// Skips the waiting and failed steps of setup `number` and every newer one that is in use or was; returns how
    /// many.
    fn skip_from(&self, number: u64) -> Result<usize> {
        let boot = self.host.boot_id()?;
        let mut skipped = 0;
        for newer in self.numbers()?.into_iter().filter(|&newer| newer >= number) {
            if matches!(self.state(newer)?, Some(State::Kept | State::Switched)) {
                skipped += steps::skip(self.disk, &self.folder(newer), &Id::ALL, &boot)?;
            }
        }
        Ok(skipped)
    }

    fn step_list(&self, number: u64, pending: bool) -> Result<StepList> {
        let boot = self.host.boot_id()?;
        let folder = self.folder(number);
        let read = if pending { steps::pending } else { steps::read };
        let steps = read(self.disk, &folder, &boot)?;
        Ok(StepList { number, steps: steps::views(&steps), lines: steps::lines(&steps) })
    }

    /// A setup that can be looked at again: `number`, by default the one in use.
    fn previous(&self, number: Option<u64>) -> Result<u64> {
        let number = match number {
            Some(number) => number,
            None => self.current()?.ok_or_else(|| Fail::not_found("No setup is in use."))?,
        };
        if !matches!(self.state(number)?, Some(State::Kept | State::Switched)) {
            return Err(Fail::not_found(format!("There is no previous setup {number}.")).into());
        }
        Ok(number)
    }

    /// The steps of setup `number`, by default of the one in use.
    pub fn steps(&self, number: Option<u64>) -> Result<StepList> {
        let _lock = self.lock()?;
        self.recover_held(false)?;
        self.step_list(self.previous(number)?, false)
    }

    /// Changes the state of one step of setup `number`; answers with all of them.
    pub fn step(&self, number: u64, id: Id, event: Event) -> Result<StepList> {
        let _lock = self.lock()?;
        self.recover_held(false)?;
        let number = self.previous(Some(number))?;
        steps::transition(self.disk, &self.folder(number), id, event, &self.host.boot_id()?)?;
        self.step_list(number, false)
    }

    /// Keeps the setup that is waiting. Returns its number and the steps that now wait to run.
    pub fn keep(&self) -> Result<StepList> {
        let _lock = self.lock()?;
        // A kept setup stays, also one whose time to be kept has just run out.
        self.recover_held(false)?;
        let Some(number) = self.current()? else { return Err(not_switched()) };
        if self.state(number)? != Some(State::Switched) {
            return Err(not_switched());
        }
        self.kept(number)?;
        let pending = self.step_list(number, true)?;
        self.tidy();
        Ok(pending)
    }

    /// What was changed in the own files since setup `number` was applied.
    fn changed_since(&self, number: u64) -> Result<Vec<Since>> {
        let mut since = Vec::new();
        for own in self.own_files(number)? {
            let current = self.own_text(&own.entry)?;
            let installed = self.stored(number, "new", &own.entry, own.new.as_ref())?;
            let mode = match own.exec {
                Some((_, new)) if current.is_some() => self.disk.executable(&self.path(&own.entry)?)? != new,
                Some(_) | None => false,
            };
            if current == installed && !mode {
                continue;
            }
            let documents = is_settings(&own.entry).then(|| {
                (plan::document(&own.entry, installed.as_deref()), plan::document(&own.entry, current.as_deref()))
            });
            let Some((Ok(installed), Ok(current))) = documents else {
                since.push(Since { file: own.entry, path: None });
                continue;
            };
            let paths = choices(self.scopes, &own.entry, &installed, &current);
            since.extend(paths.into_iter().map(|path| {
                let segments: Vec<Seg> = path.into_iter().map(Seg::Key).collect();
                Since { file: own.entry.clone(), path: Some(show_path(&segments)) }
            }));
        }
        Ok(since)
    }

    /// Every step of an undo after `Undoing`; it can run again after being stopped anywhere.
    fn finish_undo(&self, number: u64) -> Result<()> {
        let record = self.record(number)?;
        let mut targets = Vec::new();
        for own in self.own_files(number)? {
            let current = self.own_text(&own.entry)?;
            let old = self.stored(number, "old", &own.entry, own.old.as_ref())?;
            let installed = self.stored(number, "new", &own.entry, own.new.as_ref())?;
            let target = if record.keep_changes {
                with_changes(self.scopes, &own.entry, old.as_deref(), installed.as_deref(), current.as_deref())?
            } else {
                old
            };
            let exec = match own.exec {
                Some((old, new)) if record.keep_changes && current.is_some() => {
                    let now = self.disk.executable(&self.path(&own.entry)?)?;
                    Some(if now == new { old } else { now })
                }
                exec => exec.map(|(old, _)| old),
            };
            if current != installed
                && current != target
                && let Some(current) = &current
            {
                let file = self.folder(number).join("after").join(&own.entry);
                if let Some(parent) = file.parent() {
                    self.disk.make_folders(parent, FOLDER)?;
                }
                self.disk.replace(&file, current, PRIVATE)?;
            }
            targets.push((own.entry, target, exec, own.made));
        }
        match record.previous {
            Some(previous) => self.disk.link(&previous.to_string(), &self.link())?,
            None => self.disk.remove_synced(&self.link())?,
        }
        for (entry, target, exec, made) in shell_first(targets.into_iter()) {
            // A link that stands there since is the user's: it stays.
            self.put_file(&entry, target.as_deref(), exec, &made)?;
        }
        self.transition(number, State::Undone)?;
        self.disarm(number);
        Ok(())
    }

    fn start_undo(&self, number: u64, keep_changes: bool) -> Result<()> {
        let mut record = self.record(number)?;
        record.keep_changes = keep_changes;
        self.write_json(number, "setup.json", &record)?;
        self.transition(number, State::Undoing)?;
        self.finish_undo(number)
    }

    /// Takes back the setup that is waiting; with `only`, only when that one still waits.
    pub fn undo(&self, keep_changes: bool, only: Option<u64>) -> Result<Undone> {
        let _lock = self.lock()?;
        self.recover_held(false)?;
        let current = self.current()?;
        let waiting = match current {
            Some(number) => self.state(number)? == Some(State::Switched),
            None => false,
        };
        let number = match current {
            Some(number) if waiting && only.is_none_or(|only| only == number) => number,
            _ if only.is_some() => return Ok(Undone::default()),
            _ => return Err(not_switched()),
        };
        let previous = self.record(number)?.previous;
        let changed_since = self.changed_since(number)?;
        self.start_undo(number, keep_changes)?;
        self.tidy();
        Ok(Undone { number: Some(number), previous, changed_since })
    }

    /// The time to keep a setup is over, also when a restart has lost the timer.
    fn expired(&self, number: u64) -> Result<bool> {
        let record = self.record(number)?;
        let Some(deadline) = record.deadline.filter(|_| record.timed) else { return Ok(false) };
        Ok(record.boot != Some(self.host.boot_id()?) || self.host.now() >= deadline)
    }

    /// Finishes or removes every change that was stopped. `expire` also undoes a setup not kept in time.
    pub(crate) fn recover_held(&self, expire: bool) -> Result<()> {
        // The newest first: a change that did not finish is ended before the setup it was to replace is looked at.
        for number in self.numbers()?.into_iter().rev() {
            match self.state(number)? {
                Some(State::Staged) if self.current()? == Some(number) => {
                    let changed = |own: &OwnFile| own.old != own.new || own.exec.is_some_and(|(old, new)| old != new);
                    for own in shell_first(self.own_files(number)?.into_iter()).filter(changed) {
                        let wanted = self.stored(number, "new", &own.entry, own.new.as_ref())?;
                        let exec = own.exec.map(|(_, new)| new);
                        self.put_file(&own.entry, wanted.as_deref(), exec, &own.made)?;
                    }
                    self.transition(number, State::Switched)?;
                    if expire && self.expired(number)? {
                        self.start_undo(number, false)?;
                    }
                }
                None | Some(State::Staged) => self.delete(number)?,
                Some(State::Undoing) => self.finish_undo(number)?,
                Some(State::Switched) => {
                    // One that is not in use was replaced: it is never undone, which would move the link.
                    if self.current()? != Some(number) {
                        self.supersede(number)?;
                    } else if expire && self.expired(number)? {
                        self.start_undo(number, false)?;
                    }
                }
                Some(State::Kept) => {
                    self.skip_older(number)?;
                    self.take_imported(number)?;
                }
                Some(State::Undone) => {}
            }
        }
        Ok(())
    }

    pub fn recover(&self) -> Result<()> {
        // Before the first import there is nothing to lock or to finish.
        if self.numbers()?.is_empty() {
            return Ok(());
        }
        let _lock = self.lock()?;
        self.recover_held(true)
    }

    /// The compositor or the shell stopped with `result` (`SERVICE_RESULT`). Returns the setup this undid.
    pub fn session_end(&self, result: &str) -> Result<Option<u64>> {
        if result == "success" || self.current()?.is_none() {
            return Ok(None);
        }
        let _lock = self.lock()?;
        self.recover_held(true)?;
        let Some(number) = self.current()? else { return Ok(None) };
        if self.state(number)? != Some(State::Switched) {
            return Ok(None);
        }
        let file = self.folder(number).join("failures");
        let mut failures = self.disk.read(&file)?.unwrap_or_default();
        let now = self.host.now();
        let again = String::from_utf8_lossy(&failures)
            .lines()
            .filter_map(|line| line.parse::<u64>().ok())
            .any(|at| now.saturating_sub(at) <= FAILURE_WINDOW);
        failures.extend(format!("{now}\n").into_bytes());
        self.disk.replace(&file, &failures, PRIVATE)?;
        if !again {
            return Ok(None);
        }
        self.start_undo(number, false)?;
        self.tidy();
        Ok(Some(number))
    }

    /// The setups that can be restored, newest first. Reads only.
    pub fn list(&self) -> Result<Vec<Listed>> {
        let current = self.current()?;
        let boot = self.host.boot_id()?;
        let mut listed = Vec::new();
        for number in self.numbers()?.into_iter().rev() {
            let Some(state @ (State::Kept | State::Switched)) = self.state(number)? else { continue };
            let record = self.record(number)?;
            let pending = !steps::pending(self.disk, &self.folder(number), &boot)?.is_empty();
            listed.push(Listed {
                number,
                name: record.name,
                applied: record.applied,
                parts: record.parts,
                state,
                current: current == Some(number),
                timed: record.timed,
                because: record.because,
                from: record.from,
                deadline: record.deadline,
                pending,
            });
        }
        Ok(listed)
    }

    /// Keeps the newest kept setups, the one in use and the one before it; then drops pictures nothing names.
    fn prune(&self) -> Result<()> {
        let numbers = self.numbers()?;
        let current = self.current()?;
        let previous = match current {
            Some(number) => self.record(number)?.previous,
            None => None,
        };
        let mut kept = 0;
        for &number in numbers.iter().rev() {
            let in_use = current == Some(number) || previous == Some(number);
            let old = match self.state(number)? {
                Some(State::Kept) => {
                    kept += 1;
                    kept > KEPT
                }
                // The newest folder stays: the next number counts on from it.
                Some(State::Undone) => Some(&number) != numbers.last(),
                Some(State::Staged | State::Switched | State::Undoing) | None => false,
            };
            if old && !in_use {
                self.delete(number)?;
            }
        }
        self.prune_pictures()
    }

    /// Takes out of `unused` every picture that a file under `path` names.
    fn search(&self, path: &Path, depth: usize, unused: &mut BTreeMap<String, String>) -> io::Result<()> {
        if unused.is_empty() || depth > MAX_SEARCH_DEPTH {
            return Ok(());
        }
        let real = self.disk.real(path)?;
        match self.disk.kind(&real)? {
            Some(Kind::Folder) => {
                for name in self.disk.list(&real)? {
                    self.search(&real.join(name), depth + 1, unused)?;
                }
            }
            Some(Kind::File) => {
                if let Some(bytes) = self.disk.read(&real)? {
                    let text = String::from_utf8_lossy(&bytes);
                    unused.retain(|_, hash| !text.contains(hash.as_str()));
                }
            }
            Some(Kind::Other) | None => {}
        }
        Ok(())
    }

    /// `None` also for what lies where this user may not look.
    pub(crate) fn kind_if_allowed(&self, path: &Path) -> io::Result<Option<Kind>> {
        match self.disk.kind(path) {
            Err(e) if e.kind() == io::ErrorKind::PermissionDenied => Ok(None),
            kind => kind,
        }
    }

    /// The `*.toml` directly in a folder, as the owners load it.
    fn settings_in(&self, folder: &Path) -> Result<Vec<PathBuf>> {
        let names = self.disk.list(folder)?.into_iter();
        Ok(names.filter(|name| Path::new(name).extension() == Some("toml".as_ref())).map(|n| folder.join(n)).collect())
    }

    /// Every file and folder the settings of the compositor and the shell include, at any depth; they may lie anywhere.
    pub(crate) fn includes(&self) -> Result<Vec<PathBuf>> {
        let folder = self.dirs.config.join("andromeda");
        let mut files = vec![folder.join("config.toml")];
        files.extend(self.settings_in(&folder.join("shell"))?);
        let (mut opened, mut included) = (BTreeSet::new(), BTreeSet::new());
        while let Some(file) = files.pop() {
            let real = self.disk.real(&file)?;
            // Only a plain file is opened; reading anything else could wait for ever.
            if self.kind_if_allowed(&real)? != Some(Kind::File) || !opened.insert(real) {
                continue;
            }
            // One the owners may not read either includes nothing.
            let bytes = match self.disk.read(&file) {
                Err(e) if e.kind() == io::ErrorKind::PermissionDenied => continue,
                bytes => bytes?,
            };
            let Some(bytes) = bytes else { continue };
            let Ok(config) = toml::from_str::<Table>(&String::from_utf8_lossy(&bytes)) else { continue };
            let include = config.get("include").and_then(Value::as_table);
            let optional = include.and_then(|include| include.get("optional")).and_then(Value::as_table);
            let lists = [include, optional].into_iter().flatten().filter_map(|table| table.get("files"));
            for name in lists.filter_map(Value::as_array).flatten().filter_map(Value::as_str) {
                let name = expanded(name);
                let target = match name.strip_prefix("~/") {
                    Some(rest) => self.dirs.home.join(rest),
                    None => file.parent().unwrap_or(&folder).join(name),
                };
                if self.kind_if_allowed(&self.disk.real(&target)?)? == Some(Kind::Folder) {
                    files.extend(self.settings_in(&target)?);
                } else {
                    files.push(target.clone());
                }
                included.insert(target);
            }
        }
        Ok(included.into_iter().collect())
    }

    fn prune_pictures(&self) -> Result<()> {
        let folder = self.images();
        let mut unused: BTreeMap<String, String> = self
            .disk
            .list(&folder)?
            .into_iter()
            .map(|name| {
                // A temporary file a stopped run left starts with a dot, before the checksum.
                let hash = name.trim_start_matches('.').split('.').next().unwrap_or_default().to_owned();
                (name, hash)
            })
            .collect();
        if unused.is_empty() {
            return Ok(());
        }
        let mut places = self.includes()?;
        places.extend(self.numbers()?.into_iter().map(|number| self.folder(number)));
        places.push(self.dirs.config.join("andromeda"));
        places.push(self.dirs.state.join("andromeda/shell"));
        for place in places {
            // A file that cannot be read may name any of them: then all pictures stay.
            if self.search(&place, 0, &mut unused).is_err() {
                return Ok(());
            }
        }
        for name in unused.keys() {
            self.disk.remove(&folder.join(name))?;
        }
        Ok(())
    }
}
