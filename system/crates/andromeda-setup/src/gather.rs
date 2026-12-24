//! Reads this desktop.

use crate::disk::{Disk, Kind};
use crate::file::{
    Data, Found, MAX_CARRIED, MAX_CARRIED_FILE, MAX_ENTRIES, MAX_NAME, Setup, Trees, has_merge_marks, merge_marks,
    open_at, open_dir, sorted,
};
use crate::filter::{Home, Inputs, RawFile};
use crate::host::Host;
use crate::scopes::{FileRule, Root, Scopes};
use crate::{Fail, LeftOut, Part, Reason, apps, own, picture, steps};
use anyhow::Result;
use sha2::{Digest, Sha256};
use std::collections::{BTreeMap, BTreeSet, HashSet, VecDeque};
use std::ffi::OsStr;
use std::fs::File;
use std::io::{self, Read};
use std::os::fd::OwnedFd;
use std::os::unix::ffi::OsStrExt;
use std::path::{Path, PathBuf};
use std::process::{Child, Command, Stdio};
use std::sync::mpsc;
use std::time::{Duration, Instant};
use toml::Table;

pub const OWNER_LIMIT: Duration = Duration::from_secs(10);
const MAX_OUTPUT: u64 = 16 << 20;
const MAX_APP_FILE: u64 = 4 << 20;

#[derive(Debug)]
pub struct Dirs {
    pub home: PathBuf,
    pub config: PathBuf,
    pub data: PathBuf,
    pub state: PathBuf,
    /// The system's data folders, searched after `data`.
    pub shared: Vec<PathBuf>,
}

impl Dirs {
    pub fn from_env() -> Result<Dirs> {
        let absolute = |name: &str| std::env::var_os(name).map(PathBuf::from).filter(|path| path.is_absolute());
        let home = absolute("HOME")
            .filter(|path| path.parent().is_some())
            .ok_or_else(|| Fail::new("no-home", "The home folder is not set.", "Set HOME."))?;
        let shared = std::env::var_os("XDG_DATA_DIRS")
            .filter(|list| !list.is_empty())
            .unwrap_or_else(|| "/usr/local/share:/usr/share".into());
        Ok(Dirs {
            shared: std::env::split_paths(&shared).filter(|path| path.is_absolute()).collect(),
            config: absolute("XDG_CONFIG_HOME").unwrap_or_else(|| home.join(".config")),
            data: absolute("XDG_DATA_HOME").unwrap_or_else(|| home.join(".local/share")),
            state: absolute("XDG_STATE_HOME").unwrap_or_else(|| home.join(".local/state")),
            home,
        })
    }

    pub(crate) fn root(&self, root: Root) -> PathBuf {
        match root {
            Root::Config => &self.config,
            Root::Data => &self.data,
            Root::State => &self.state,
        }
        .join("andromeda")
    }

    /// Where an entry is on this computer: `<root>/<path>` of the scopes data, or `home/<path>` for your own file.
    pub fn entry(&self, entry: &str) -> Option<PathBuf> {
        let (root, path) = entry.split_once('/')?;
        if root == "home" {
            return Some(self.home.join(path));
        }
        Some(self.root(Root::from_name(root)?).join(path))
    }
}

pub fn sha256(bytes: &[u8]) -> String {
    hex(&Sha256::digest(bytes))
}

pub fn hex(bytes: &[u8]) -> String {
    const DIGITS: &[u8; 16] = b"0123456789abcdef";
    bytes.iter().flat_map(|b| [b >> 4, b & 15]).map(|n| char::from(DIGITS[usize::from(n)])).collect()
}

#[derive(Debug, Default)]
pub struct Owners {
    pub merged: Trees,
    pub full: Trees,
    pub andromeda: String,
}

fn drain(pipe: impl Read + Send + 'static) -> mpsc::Receiver<io::Result<Vec<u8>>> {
    let (send, receive) = mpsc::channel();
    std::thread::spawn(move || {
        let mut bytes = Vec::new();
        let result = pipe.take(MAX_OUTPUT + 1).read_to_end(&mut bytes).map(|_| bytes);
        // The receiver is gone once the program ran out of time.
        drop(send.send(result));
    });
    receive
}

fn stop(mut child: Child, program: &str, limit: Duration) -> anyhow::Error {
    drop(child.kill());
    drop(child.wait());
    let message = format!("{program} did not answer within {} seconds.", limit.as_secs());
    Fail::new("owner-timeout", message, "Try again.").into()
}

fn run(program: &str, args: &[&str], trial: Option<&Path>, limit: Duration) -> Result<String> {
    let mut command = Command::new(program);
    // Only a trial reads another setup than the one in use.
    match trial {
        Some(folder) => command.env(TRIAL, folder),
        None => command.env_remove(TRIAL),
    };
    command.args(args);
    output(command, limit)
}

/// What the program of `command` prints within `limit`.
pub(crate) fn output(mut command: Command, limit: Duration) -> Result<String> {
    let deadline = Instant::now() + limit;
    let words: Vec<_> =
        std::iter::once(command.get_program()).chain(command.get_args()).map(OsStr::to_string_lossy).collect();
    let (program, line) = (words.first().map(ToString::to_string).unwrap_or_default(), words.join(" "));
    let program = program.as_str();
    let mut child =
        command.stdin(Stdio::null()).stdout(Stdio::piped()).stderr(Stdio::piped()).spawn().map_err(|e| {
            let code = if e.kind() == io::ErrorKind::NotFound { "owner-missing" } else { "owner-failed" };
            Fail::new(code, format!("{program} cannot be started: {e}"), "Install Andromeda.")
        })?;
    let (Some(stdout), Some(stderr)) = (child.stdout.take(), child.stderr.take()) else {
        return Err(stop(child, program, limit));
    };
    let (stdout, stderr) = (drain(stdout), drain(stderr));
    let left = || deadline.saturating_duration_since(Instant::now());
    let (Ok(out), Ok(err)) = (stdout.recv_timeout(left()), stderr.recv_timeout(left())) else {
        return Err(stop(child, program, limit));
    };
    let status = loop {
        if let Some(status) = child.try_wait()? {
            break status;
        }
        if left().is_zero() {
            return Err(stop(child, program, limit));
        }
        std::thread::sleep(Duration::from_millis(1));
    };
    if !status.success() {
        let err = String::from_utf8_lossy(&err.unwrap_or_default()).trim().to_owned();
        let message = format!("{line} failed ({status}): {err}");
        return Err(Fail::new("owner-failed", message, "Fix that first; nothing was written.").into());
    }
    let out = out?;
    let too_long = out.len() as u64 > MAX_OUTPUT;
    String::from_utf8(out).ok().filter(|_| !too_long).ok_or_else(|| {
        Fail::new("owner-output", format!("{line} printed something that is not settings."), "Update Andromeda.").into()
    })
}

fn settings(program: &str, form: &str, trial: Option<&Path>, limit: Duration) -> Result<Table> {
    let text = run(program, &["config", "export", form], trial, limit)?;
    toml::from_str(&text).map_err(|_| {
        let message = format!("{program} config export {form} printed something that is not settings.");
        Fail::new("owner-output", message, "Update Andromeda.").into()
    })
}

/// Each shortcut as the compositor spells it, one for each of `keys`, which hold no line break.
pub fn chords(limit: Duration, keys: &[String]) -> Result<Vec<String>> {
    let mut args = vec!["config", "chords"];
    args.extend(keys.iter().map(String::as_str));
    let text = run("andromeda", &args, None, limit)?;
    let forms: Vec<String> = text.lines().map(str::to_owned).collect();
    if forms.len() != keys.len() {
        let message = "andromeda config chords did not answer for every shortcut.";
        return Err(Fail::new("owner-output", message, "Update Andromeda.").into());
    }
    Ok(forms)
}

/// The folder of a setup that the owners read instead of the files in use (`protocol/setup_layer.h`).
const TRIAL: &str = "ANDROMEDA_SETUP_DIR";

/// Asks the compositor and the shell at the same time. With `trial`, they read the setup in that folder.
pub fn owners(limit: Duration, trial: Option<&Path>) -> Result<Owners> {
    std::thread::scope(|scope| {
        let ask =
            |program: &'static str, form: &'static str| scope.spawn(move || settings(program, form, trial, limit));
        let asked = [
            ("compositor", ask("andromeda", "merged"), ask("andromeda", "full")),
            ("shell", ask("andromeda-shell", "merged"), ask("andromeda-shell", "full")),
        ];
        let version = scope.spawn(move || version(limit));
        let lost = || anyhow::anyhow!("a reader thread stopped");
        let mut owners = Owners::default();
        for (owner, merged, full) in asked {
            owners.merged.insert(owner.to_owned(), merged.join().map_err(|_| lost())??);
            owners.full.insert(owner.to_owned(), full.join().map_err(|_| lost())??);
        }
        owners.andromeda = version.join().map_err(|_| lost())??;
        Ok(owners)
    })
}

/// This Andromeda's name and version, without the revision.
pub fn version(limit: Duration) -> Result<String> {
    let printed = run("andromeda", &["--version"], None, limit)?;
    Ok(printed.split_whitespace().take(2).collect::<Vec<_>>().join(" "))
}

/// Why a settings document on disk cannot be taken.
enum Broken {
    MergeMarks,
    Other(String),
}

/// A settings document on disk: `None` when there is none.
fn document(path: &Path) -> Result<Option<Table>, Broken> {
    let flags = rustix::fs::OFlags::RDONLY | rustix::fs::OFlags::NONBLOCK | rustix::fs::OFlags::CLOEXEC;
    let file = match rustix::fs::open(path, flags, rustix::fs::Mode::empty()) {
        Ok(fd) => File::from(fd),
        Err(rustix::io::Errno::NOENT | rustix::io::Errno::NOTDIR) => return Ok(None),
        Err(e) => return Err(Broken::Other(e.to_string())),
    };
    if !file.metadata().is_ok_and(|m| m.is_file() && m.len() <= MAX_APP_FILE) {
        return Err(Broken::Other("not a settings file".to_owned()));
    }
    let text = io::read_to_string(file.take(MAX_APP_FILE)).map_err(|e| Broken::Other(e.to_string()))?;
    if has_merge_marks(&text, true) {
        return Err(Broken::MergeMarks);
    }
    toml::from_str(&text).map(Some).map_err(|e: toml::de::Error| Broken::Other(e.message().to_owned()))
}

/// The settings file of `app`.
pub fn app_path(dirs: &Dirs, app: &str) -> PathBuf {
    dirs.root(Root::Config).join(format!("{app}.toml"))
}

/// Where the defaults of `app` are looked for, the first first.
pub fn default_files<'a>(dirs: &'a Dirs, app: &'a str) -> impl Iterator<Item = PathBuf> + 'a {
    let folders = std::iter::once(&dirs.data).chain(&dirs.shared);
    folders.map(move |folder| folder.join("andromeda/settings-defaults").join(format!("{app}.toml")))
}

/// The settings file of each app, under `app.<name>`. A missing file is no choices.
pub fn apps(dirs: &Dirs, scopes: &Scopes) -> Result<Trees> {
    let mut trees = Trees::new();
    for app in scopes.apps() {
        let path = app_path(dirs, app);
        let found = document(&path).map_err(|broken| match broken {
            Broken::MergeMarks => merge_marks(&path.display().to_string()),
            Broken::Other(why) => {
                let message = format!("{} cannot be read: {why}", path.display());
                Fail::new("app-settings", message, "Fix that file; nothing was written.").into()
            }
        })?;
        trees.extend(found.map(|table| (format!("app.{app}"), table)));
    }
    Ok(trees)
}

/// The defaults each installed app ships, under `app.<name>`, and those that cannot be read.
pub fn app_defaults(dirs: &Dirs, scopes: &Scopes) -> (Trees, Vec<LeftOut>) {
    let (mut trees, mut left) = (Trees::new(), Vec::new());
    for app in scopes.apps() {
        let owner = format!("app.{app}");
        match default_files(dirs, app).find_map(|path| document(&path).transpose()) {
            Some(Ok(table)) => drop(trees.insert(owner, table)),
            Some(Err(_)) => {
                let path = format!("settings-defaults/{app}.toml");
                left.push(LeftOut { owner, path, reason: Reason::Unreadable });
            }
            None => {}
        }
    }
    (trees, left)
}

struct Reader {
    files: Vec<RawFile>,
    left: Vec<LeftOut>,
    bytes: u64,
}

impl Reader {
    fn leave(&mut self, name: &str, reason: Reason) {
        self.left.push(LeftOut { owner: "files".to_owned(), path: name.to_owned(), reason });
    }

    fn file(&mut self, name: String, file: File, size: u64) {
        if size > MAX_CARRIED_FILE || self.bytes + size > MAX_CARRIED {
            return self.leave(&name, Reason::TooLarge);
        }
        let mut bytes = Vec::new();
        if file.take(size).read_to_end(&mut bytes).is_err() {
            return self.leave(&name, Reason::Unreadable);
        }
        self.bytes += size;
        self.files.push(RawFile { name, bytes });
    }

    fn entry(&mut self, parent: &OwnedFd, leaf: &OsStr, name: String, folder: bool) {
        match open_at(parent, leaf) {
            Ok(None) => {}
            Ok(Some(Found::File(file, size))) if !folder => self.file(name, file, size),
            Ok(Some(Found::Dir(dir))) if folder => self.folder(&dir, &name),
            Ok(Some(Found::Link)) => self.leave(&name, Reason::Link),
            Ok(Some(_)) => self.leave(&name, Reason::Special),
            Err(_) => self.leave(&name, Reason::Unreadable),
        }
    }

    fn folder(&mut self, dir: &OwnedFd, name: &str) {
        let Ok(leaves) = sorted(dir) else { return self.leave(name, Reason::Unreadable) };
        for leaf in leaves.iter().filter(|leaf| data_name(leaf)) {
            if self.files.len() >= MAX_ENTRIES {
                return self.leave(name, Reason::TooMany);
            }
            let Some(text) = leaf.to_str().filter(|name| !name.contains(char::is_control)) else {
                self.leave(name, Reason::NameTooLong);
                continue;
            };
            let child = format!("{name}/{text}");
            if child.len() > MAX_NAME {
                self.leave(name, Reason::NameTooLong);
                continue;
            }
            match open_at(dir, leaf) {
                Ok(Some(Found::Dir(inner))) => self.folder(&inner, &child),
                _ => self.entry(dir, leaf, child, false),
            }
        }
    }

    fn rule(&mut self, root: &Path, rule: &FileRule) {
        let name = format!("files/{}/{}", rule.root.name(), rule.path);
        // The `andromeda` folder itself may be a link into the user's own files; nothing below it is followed.
        let Ok(mut parent) = open_dir(root) else { return };
        let (folders, leaf) = rule.path.rsplit_once('/').map_or(("", rule.path.as_str()), |(a, b)| (a, b));
        for folder in folders.split('/').filter(|s| !s.is_empty()) {
            match open_at(&parent, OsStr::new(folder)) {
                Ok(Some(Found::Dir(dir))) => parent = dir,
                Ok(None) => return,
                Ok(Some(Found::Link)) => return self.leave(&name, Reason::Link),
                Ok(Some(_)) => return self.leave(&name, Reason::Special),
                Err(_) => return self.leave(&name, Reason::Unreadable),
            }
        }
        self.entry(&parent, OsStr::new(leaf), name, rule.folder);
    }
}

/// A dot-name in a data folder belongs to whatever tool made it (`.git`, `.claude`), not to the setup.
fn data_name(name: &OsStr) -> bool {
    !name.as_bytes().starts_with(b".")
}

/// `.git` in a folder of your own is not looked into.
fn own_name(name: &OsStr) -> bool {
    name != ".git"
}

/// The data files and folders an export of `parts` reads.
pub fn rules<'a>(scopes: &'a Scopes, parts: &'a BTreeSet<Part>) -> impl Iterator<Item = &'a FileRule> + 'a {
    scopes.files.iter().filter(|rule| rule.part.is_some_and(|part| parts.contains(&part)))
}

/// Where the file or folder of a rule is.
pub fn rule_path(dirs: &Dirs, rule: &FileRule) -> PathBuf {
    dirs.root(rule.root).join(&rule.path)
}

/// Whether an export of `parts` reads the files of the apps.
pub fn reads_apps(parts: &BTreeSet<Part>) -> bool {
    parts.contains(&Part::App) || parts.contains(&Part::Command)
}

/// The listed data files of `parts`, and those that are left behind.
pub fn files(dirs: &Dirs, scopes: &Scopes, parts: &BTreeSet<Part>) -> (Vec<RawFile>, Vec<LeftOut>) {
    let mut reader = Reader { files: Vec::new(), left: Vec::new(), bytes: 0 };
    for rule in rules(scopes, parts) {
        reader.rule(&dirs.root(rule.root), rule);
    }
    (reader.files, reader.left)
}

/// Whose names a walk for `folders` takes.
#[derive(Debug, Clone, Copy)]
pub enum Tree {
    Data,
    Own,
}

/// `roots` and the folders below them that an export walks, never through a link: the upper ones first, `limit` at most.
pub fn folders(disk: &Disk, dirs: &Dirs, roots: Vec<(Tree, PathBuf)>, limit: usize) -> Result<Vec<PathBuf>> {
    let check = own::Check::new(disk, dirs)?;
    let folder = |path: &Path| match disk.kind(path) {
        Err(e) if e.kind() == io::ErrorKind::PermissionDenied => Ok(false),
        kind => kind.map(|kind| kind == Some(Kind::Folder)),
    };
    let mut queue = VecDeque::from(roots);
    let mut out = Vec::new();
    while out.len() < limit {
        let Some((tree, path)) = queue.pop_front() else { break };
        // A missing folder or a link is watched where it stands; nothing below it is read.
        let names = match folder(&path)?.then(|| disk.list(&path)) {
            None => Vec::new(),
            Some(Err(e)) if e.kind() == io::ErrorKind::PermissionDenied => Vec::new(),
            Some(names) => names?,
        };
        for name in &names {
            let child = path.join(name);
            let entered = match tree {
                Tree::Data => data_name(OsStr::new(name)),
                Tree::Own => {
                    let below = child.strip_prefix(&dirs.home).ok().and_then(Path::to_str);
                    let below = below.map(|below| check.private(disk, below)).transpose()?;
                    own_name(OsStr::new(name)) && below == Some(false)
                }
            };
            if entered && folder(&child)? {
                queue.push_back((tree, child));
            }
        }
        out.push(path);
    }
    Ok(out)
}

/// What is installed here, as far as it can be read.
pub fn installed(host: &dyn Host) -> apps::Present {
    let flatpaks = host.flatpaks().ok().flatten();
    let list = flatpaks.as_deref().unwrap_or_default();
    let listed = || -> Result<(apps::Installed, BTreeSet<String>)> {
        let here = apps::Here::read(host.root(), list)?;
        anyhow::ensure!(here.arch(), "there is no pacman");
        let sync = host.sync_names()?;
        // Without the sync databases every package would pass for one of the AUR.
        anyhow::ensure!(!sync.is_empty(), "the sync databases list nothing");
        Ok((here.apps(&sync)?, here.packages()))
    };
    let only = apps::Here::flatpaks(list);
    let (installed, packages) = match listed() {
        Ok((installed, packages)) => (installed, Some(packages)),
        Err(_) => (only.apps(&HashSet::new()).unwrap_or_default(), None),
    };
    apps::Present { installed, packages, flatpaks: flatpaks.is_some().then(|| only.flatpak_ids()) }
}

/// What a setup asks for outside the settings files, and what this computer has of it: what an import reads.
pub struct Asked {
    /// Of the chosen parts, the values this computer knows.
    pub wanted: steps::Wanted,
    pub apps: apps::Here,
    pub system: steps::System,
    /// The values of the setup this computer does not know.
    pub unknown: Vec<LeftOut>,
}

pub fn asked(host: &dyn Host, file: &Setup, chosen: steps::Chosen) -> Result<Asked> {
    let root = host.root();
    let (mut wanted, mut unknown) = (steps::Wanted::default(), Vec::new());
    let mut system = steps::System::default();
    if chosen.system && !file.system.is_empty() {
        (wanted.system, unknown) = steps::System::from_table(&file.system, root)?;
        system = steps::System::read(root)?.0;
    }
    let mut here = apps::Here::flatpaks("");
    if chosen.apps && !file.apps.is_empty() {
        wanted.apps.clone_from(&file.apps);
        let flatpaks = if file.apps.flatpak.is_empty() { None } else { host.flatpaks()? };
        here = apps::Here::read(root, &flatpaks.unwrap_or_default())?;
    }
    Ok(Asked { wanted, apps: here, system, unknown })
}

impl Asked {
    /// The steps that bring this computer to the setup.
    pub fn steps(&self, chosen: steps::Chosen) -> steps::Steps {
        let here = steps::Computer { apps: &self.apps, system: self.system.clone() };
        steps::plan(&self.wanted, &here, chosen)
    }
}

/// A setup that lists more apps of one kind could not be read.
pub fn check_app_count(apps: &apps::Apps) -> Result<()> {
    if apps.lists().iter().any(|(_, names)| names.len() > apps::MAX_NAMES) {
        let message = format!("A setup cannot list more than {} apps of one kind.", apps::MAX_NAMES);
        return Err(Fail::new("too-many-apps", message, "Export without the apps part.").into());
    }
    Ok(())
}

/// Adds what an export of `parts` holds beside settings and files: the list of apps, the language and the time zone.
/// Returns what is installed here when `parts` asks for the apps.
pub fn outside(host: &dyn Host, parts: &BTreeSet<Part>, inputs: &mut Inputs) -> Result<Option<apps::Present>> {
    if parts.contains(&Part::System) {
        let (system, refused) = steps::System::listed(host.root());
        inputs.system = system.to_table();
        inputs.left_out.extend(refused);
    }
    if !parts.contains(&Part::Apps) {
        return Ok(None);
    }
    let present = installed(host);
    let mut left = |path: &str, reason| {
        inputs.left_out.push(LeftOut { owner: "apps".into(), path: path.into(), reason });
    };
    if present.flatpaks.is_none() {
        left("flatpak", Reason::Unreadable);
    }
    if present.packages.is_none() {
        for list in ["repo", "tools", "aur"] {
            left(list, Reason::Unreadable);
        }
    }
    for name in &present.installed.unusable {
        left(name, Reason::Unusable);
    }
    check_app_count(&present.installed.apps)?;
    inputs.apps.clone_from(&present.installed.apps);
    Ok(Some(present))
}

/// Everything read from this desktop; `parts` picks which data files are opened. `target` is the setup being
/// written, which must not hold itself.
pub fn inputs(
    owners: &Owners,
    dirs: &Dirs,
    scopes: &Scopes,
    disk: &Disk,
    parts: &BTreeSet<Part>,
    target: Option<&Path>,
) -> Result<Inputs> {
    let mut inputs = Inputs {
        merged: owners.merged.clone(),
        full: owners.full.clone(),
        andromeda: owners.andromeda.clone(),
        ..Inputs::default()
    };
    (inputs.files, inputs.left_out) = files(dirs, scopes, parts);
    if reads_apps(parts) {
        inputs.merged.extend(apps(dirs, scopes)?);
        let (defaults, unread) = app_defaults(dirs, scopes);
        inputs.full.extend(defaults);
        inputs.left_out.extend(unread);
    }
    if parts.contains(&Part::Files) {
        let entries = own::read(disk, &dirs.state.join("andromeda/setups"))?;
        own(disk, dirs, entries, target, true)?.add_to(&mut inputs)?;
    }
    Ok(inputs)
}

/// Your own files as they are on disk.
#[derive(Debug, Default)]
pub struct Own {
    pub entries: Vec<String>,
    pub files: Vec<RawFile>,
    /// The names in `files` the owner may run.
    pub exec: BTreeSet<String>,
    pub left_out: Vec<LeftOut>,
    /// The path below home and the size of every file found.
    pub sizes: Vec<(String, u64)>,
    /// What all of them hold, also when that is more than `own::LIMIT`; what is over it is not read.
    pub bytes: u64,
}

impl Own {
    /// Adds them to what an export reads; more than `own::LIMIT` refuses the part.
    pub fn add_to(self, inputs: &mut Inputs) -> Result<()> {
        if self.bytes > own::LIMIT {
            return Err(own::too_large(self.bytes));
        }
        inputs.own = self.entries;
        inputs.files.extend(self.files);
        inputs.exec = self.exec;
        inputs.left_out.extend(self.left_out);
        Ok(())
    }
}

struct OwnWalk<'a> {
    disk: &'a Disk,
    check: own::Check,
    /// The real path of what is being written, which must not hold itself.
    skip: Option<PathBuf>,
    home: PathBuf,
    /// Whether the files are read, or only counted.
    contents: bool,
    out: Own,
    seen: BTreeSet<String>,
}

impl OwnWalk<'_> {
    fn leave(&mut self, relative: &str, reason: Reason) {
        let path = format!("{}{relative}", own::PREFIX);
        self.out.left_out.push(LeftOut { owner: "files".to_owned(), path, reason });
    }

    fn file(&mut self, relative: &str, file: File, size: u64) {
        let name = format!("{}{relative}", own::PREFIX);
        if !self.seen.insert(name.clone()) {
            return;
        }
        if self.out.sizes.len() >= MAX_ENTRIES {
            return self.leave(relative, Reason::TooMany);
        }
        self.out.sizes.push((relative.to_owned(), size));
        self.out.bytes = self.out.bytes.saturating_add(size);
        if self.out.bytes > own::LIMIT || !self.contents {
            return;
        }
        let runs = rustix::fs::fstat(&file).is_ok_and(|stat| stat.st_mode & 0o100 != 0);
        let mut bytes = Vec::new();
        if file.take(size).read_to_end(&mut bytes).is_err() {
            return self.leave(relative, Reason::Unreadable);
        }
        if runs {
            self.out.exec.insert(name.clone());
        }
        self.out.files.push(RawFile { name, bytes });
    }

    /// What stands at `leaf` in `parent`, never through a link; `.git` is not looked into.
    fn entry(&mut self, parent: &OwnedFd, leaf: &OsStr, relative: &str) -> Result<()> {
        if self.check.private(self.disk, relative)? {
            self.leave(relative, Reason::Private);
            return Ok(());
        }
        if self.skip.as_deref() == Some(self.home.join(relative).as_path()) {
            return Ok(());
        }
        self.disk.step("read", &self.home.join(relative))?;
        match open_at(parent, leaf) {
            Ok(None) => {}
            Ok(Some(Found::File(file, size))) => self.file(relative, file, size),
            Ok(Some(Found::Dir(dir))) => self.folder(&dir, relative)?,
            Ok(Some(Found::Link)) => self.leave(relative, Reason::Link),
            Ok(Some(Found::Special)) => self.leave(relative, Reason::Special),
            Err(_) => self.leave(relative, Reason::Unreadable),
        }
        Ok(())
    }

    fn folder(&mut self, dir: &OwnedFd, relative: &str) -> Result<()> {
        let Ok(leaves) = sorted(dir) else {
            self.leave(relative, Reason::Unreadable);
            return Ok(());
        };
        for leaf in leaves.iter().filter(|leaf| own_name(leaf)) {
            if self.out.sizes.len() >= MAX_ENTRIES {
                self.leave(relative, Reason::TooMany);
                return Ok(());
            }
            let child = leaf.to_str().filter(|name| !name.contains(char::is_control));
            let child = child.map(|name| format!("{relative}/{name}"));
            match child.filter(|child| child.len() + own::PREFIX.len() <= MAX_NAME) {
                Some(child) => self.entry(dir, leaf, &child)?,
                None => self.leave(relative, Reason::NameTooLong),
            }
        }
        Ok(())
    }

    /// Goes from home down to `relative` without following a link, then takes what is there.
    fn listed(&mut self, relative: &str) -> Result<()> {
        if self.check.private(self.disk, relative)? {
            self.leave(relative, Reason::Private);
            return Ok(());
        }
        // A parent that is now a file makes the path as gone as a removed one.
        if let Err(e) = std::fs::symlink_metadata(self.home.join(relative))
            && matches!(e.kind(), io::ErrorKind::NotFound | io::ErrorKind::NotADirectory)
        {
            self.leave(relative, Reason::Missing);
            return Ok(());
        }
        let Ok(mut parent) = open_dir(&self.home) else { return Ok(()) };
        let (folders, leaf) = relative.rsplit_once('/').map_or(("", relative), |(a, b)| (a, b));
        for folder in folders.split('/').filter(|segment| !segment.is_empty()) {
            match open_at(&parent, OsStr::new(folder)) {
                Ok(Some(Found::Dir(dir))) => parent = dir,
                Ok(Some(Found::Link)) => {
                    self.leave(relative, Reason::Link);
                    return Ok(());
                }
                Ok(None | Some(Found::File(..) | Found::Special)) => return Ok(()),
                Err(_) => {
                    self.leave(relative, Reason::Unreadable);
                    return Ok(());
                }
            }
        }
        self.entry(&parent, OsStr::new(leaf), relative)
    }
}

/// The files of these paths below home. `skip` is the setup being written, when it lies among them. Without
/// `contents` they are only counted.
pub fn own(disk: &Disk, dirs: &Dirs, entries: Vec<String>, skip: Option<&Path>, contents: bool) -> Result<Own> {
    let home = disk.canonical(&dirs.home)?;
    let skip = skip.map(|path| disk.canonical(path)).transpose()?;
    // The walk and the skipped path are compared in the same spelling of home.
    let skip = skip.map(|path| match path.strip_prefix(&home) {
        Ok(below) => dirs.home.join(below),
        Err(_) => path,
    });
    let mut walk = OwnWalk {
        disk,
        check: own::Check::new(disk, dirs)?,
        skip,
        home: dirs.home.clone(),
        contents,
        seen: BTreeSet::new(),
        out: Own::default(),
    };
    for entry in &entries {
        walk.listed(entry)?;
    }
    walk.out.entries = entries;
    Ok(walk.out)
}

#[derive(Debug)]
pub struct Picture {
    pub sha256: String,
    pub size: u64,
    pub extension: String,
    pub data: Data,
}

/// The pictures settings name, each read once. After `seal` nothing more is opened.
#[derive(Debug)]
pub struct Pictures {
    home: Home,
    dir: PathBuf,
    seen: BTreeMap<String, Option<Result<std::rc::Rc<Picture>, Reason>>>,
    sealed: bool,
}

fn extension(path: &Path) -> Option<String> {
    let extension = path.extension()?.to_str()?.to_ascii_lowercase();
    picture::EXTENSIONS.contains(&extension.as_str()).then_some(extension)
}

/// The checksum and size are of the picture without its details, which is what gets packed.
fn read_picture(path: PathBuf, extension: String) -> Result<Picture, Reason> {
    let read = || -> io::Result<Vec<u8>> {
        let flags = rustix::fs::OFlags::RDONLY | rustix::fs::OFlags::NONBLOCK | rustix::fs::OFlags::CLOEXEC;
        let file = File::from(rustix::fs::open(&path, flags, rustix::fs::Mode::empty())?);
        let mut bytes = Vec::new();
        file.take(MAX_CARRIED_FILE).read_to_end(&mut bytes)?;
        Ok(bytes)
    };
    let bytes = read().map_err(|_| Reason::Unreadable)?;
    let cleaned = picture::clean(&extension, &bytes)?;
    let (sha256, size) = (sha256(&cleaned), cleaned.len() as u64);
    let data = if extension == "svg" { Data::Bytes(cleaned.into_owned()) } else { Data::Path(path) };
    Ok(Picture { sha256, size, extension, data })
}

impl Pictures {
    pub fn new(home: &Path) -> Pictures {
        Pictures {
            home: Home::new(home),
            dir: home.canonicalize().unwrap_or_else(|_| home.to_owned()),
            seen: BTreeMap::new(),
            sealed: false,
        }
    }

    pub fn home(&self) -> &Home {
        &self.home
    }

    pub fn seal(&mut self) {
        self.sealed = true;
    }

    /// Where below home every picture that was asked for is or would be.
    pub fn places(&self) -> impl Iterator<Item = &str> {
        let below = self.seen.keys().filter_map(|text| self.home.below(text));
        below.filter(|below| extension(Path::new(below)).is_some())
    }

    /// `None` when `text` is not a picture under home.
    pub fn get(&mut self, text: &str) -> Option<Result<std::rc::Rc<Picture>, Reason>> {
        if let Some(found) = self.seen.get(text) {
            return found.clone();
        }
        if self.sealed {
            return None;
        }
        let found = self.look(text);
        self.seen.insert(text.to_owned(), found.clone());
        found
    }

    fn look(&self, text: &str) -> Option<Result<std::rc::Rc<Picture>, Reason>> {
        let below = self.home.below(text)?;
        extension(Path::new(below))?;
        let path = self.dir.join(below).canonicalize().ok()?;
        // A link may lead to another picture under home, never out of it or to another kind of file.
        if !path.starts_with(&self.dir) {
            return None;
        }
        let extension = extension(&path)?;
        let meta = path.metadata().ok()?;
        if !meta.is_file() {
            return None;
        }
        if meta.len() > MAX_CARRIED_FILE {
            return Some(Err(Reason::TooLarge));
        }
        Some(read_picture(path, extension).map(std::rc::Rc::new))
    }
}
