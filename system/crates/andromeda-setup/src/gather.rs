//! Reads this desktop.

use crate::file::{
    Data, Found, MAX_CARRIED, MAX_CARRIED_FILE, MAX_ENTRIES, MAX_NAME, Trees, open_at, open_dir, sorted,
};
use crate::filter::{Home, RawFile};
use crate::scopes::{FileRule, Root, Scopes};
use crate::{Fail, LeftOut, Part, Reason, picture};
use anyhow::Result;
use sha2::{Digest, Sha256};
use std::collections::{BTreeMap, BTreeSet};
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

    fn root(&self, root: Root) -> PathBuf {
        match root {
            Root::Config => &self.config,
            Root::Data => &self.data,
            Root::State => &self.state,
        }
        .join("andromeda")
    }

    /// Where a `<root>/<path>` entry of the scopes data is on this computer.
    pub fn entry(&self, entry: &str) -> Option<PathBuf> {
        let (root, path) = entry.split_once('/')?;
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
    let deadline = Instant::now() + limit;
    let mut command = Command::new(program);
    // Only a trial reads another setup than the one in use.
    match trial {
        Some(folder) => command.env(TRIAL, folder),
        None => command.env_remove(TRIAL),
    };
    let mut child =
        command.args(args).stdin(Stdio::null()).stdout(Stdio::piped()).stderr(Stdio::piped()).spawn().map_err(|e| {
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
    let command = format!("{program} {}", args.join(" "));
    if !status.success() {
        let err = String::from_utf8_lossy(&err.unwrap_or_default()).trim().to_owned();
        let message = format!("{command} failed ({status}): {err}");
        return Err(Fail::new("owner-failed", message, "Fix that first; nothing was written.").into());
    }
    let out = out?;
    let too_long = out.len() as u64 > MAX_OUTPUT;
    String::from_utf8(out).ok().filter(|_| !too_long).ok_or_else(|| {
        Fail::new("owner-output", format!("{command} printed something that is not settings."), "Update Andromeda.")
            .into()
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
        let version = scope.spawn(move || run("andromeda", &["--version"], None, limit));
        let lost = || anyhow::anyhow!("a reader thread stopped");
        let mut owners = Owners::default();
        for (owner, merged, full) in asked {
            owners.merged.insert(owner.to_owned(), merged.join().map_err(|_| lost())??);
            owners.full.insert(owner.to_owned(), full.join().map_err(|_| lost())??);
        }
        let version = version.join().map_err(|_| lost())??;
        owners.andromeda = version.split_whitespace().take(2).collect::<Vec<_>>().join(" ");
        Ok(owners)
    })
}

/// A settings document on disk: `None` when there is none, else why it cannot be taken.
fn document(path: &Path) -> Result<Option<Table>, String> {
    let flags = rustix::fs::OFlags::RDONLY | rustix::fs::OFlags::NONBLOCK | rustix::fs::OFlags::CLOEXEC;
    let file = match rustix::fs::open(path, flags, rustix::fs::Mode::empty()) {
        Ok(fd) => File::from(fd),
        Err(rustix::io::Errno::NOENT | rustix::io::Errno::NOTDIR) => return Ok(None),
        Err(e) => return Err(e.to_string()),
    };
    if !file.metadata().is_ok_and(|m| m.is_file() && m.len() <= MAX_APP_FILE) {
        return Err("not a settings file".to_owned());
    }
    let text = io::read_to_string(file.take(MAX_APP_FILE)).map_err(|e| e.to_string())?;
    toml::from_str(&text).map(Some).map_err(|e: toml::de::Error| e.message().to_owned())
}

/// The settings file of each app, under `app.<name>`. A missing file is no choices.
pub fn apps(dirs: &Dirs, scopes: &Scopes) -> Result<Trees> {
    let mut trees = Trees::new();
    for app in scopes.apps() {
        let path = dirs.root(Root::Config).join(format!("{app}.toml"));
        let found = document(&path).map_err(|why| {
            let message = format!("{} cannot be read: {why}", path.display());
            Fail::new("app-settings", message, "Fix that file; nothing was written.")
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
        let name = format!("settings-defaults/{app}.toml");
        let mut folders = std::iter::once(&dirs.data).chain(&dirs.shared);
        match folders.find_map(|folder| document(&folder.join("andromeda").join(&name)).transpose()) {
            Some(Ok(table)) => drop(trees.insert(owner, table)),
            Some(Err(_)) => left.push(LeftOut { owner, path: name, reason: Reason::Unreadable }),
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
        // A dot-name belongs to whatever tool made it (`.git`, `.claude`), not to the setup.
        for leaf in leaves.iter().filter(|leaf| !leaf.as_bytes().starts_with(b".")) {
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

/// The listed data files of `parts`, and those that are left behind.
pub fn files(dirs: &Dirs, scopes: &Scopes, parts: &BTreeSet<Part>) -> (Vec<RawFile>, Vec<LeftOut>) {
    let mut reader = Reader { files: Vec::new(), left: Vec::new(), bytes: 0 };
    for rule in &scopes.files {
        if rule.part.is_some_and(|part| parts.contains(&part)) {
            reader.rule(&dirs.root(rule.root), rule);
        }
    }
    (reader.files, reader.left)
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
