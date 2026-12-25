//! Your own files: the places that never travel, the list of what the user added, and which entry a file belongs to.

use crate::disk::{Below, Disk, Kind};
use crate::gather::{self, Dirs};
use crate::switch::{PRIVATE, Setups};
use crate::{Fail, LeftOut, Reason, size};
use anyhow::Result;
use serde::Serialize;
use std::collections::BTreeSet;
use std::path::{Component, Path, PathBuf};

/// Below home, never on export and never on import: keys, accounts, browsers, our own folders and what starts
/// programs by itself.
pub const NEVER: [&str; 48] = [
    ".ssh",
    ".gnupg",
    ".pki",
    ".password-store",
    ".local/share/keyrings",
    ".config/andromeda",
    ".local/state/andromeda",
    ".local/share/andromeda",
    ".config/systemd",
    ".config/autostart",
    ".local/share/systemd",
    ".config/containers/systemd",
    ".local/share/dbus-1",
    ".config/environment.d",
    ".pam_environment",
    ".config/user-tmpfiles.d",
    ".local/share/user-tmpfiles.d",
    ".mozilla",
    ".config/google-chrome",
    ".config/chromium",
    ".config/BraveSoftware",
    ".aws",
    ".kube",
    ".docker",
    ".netrc",
    ".git-credentials",
    ".config/gh",
    ".config/gcloud",
    ".azure",
    ".thunderbird",
    ".config/rclone",
    ".npmrc",
    ".pypirc",
    ".cargo/credentials.toml",
    ".cargo/credentials",
    ".config/Signal",
    ".config/microsoft-edge",
    ".config/vivaldi",
    ".config/opera",
    ".librewolf",
    ".zen",
    ".config/op",
    ".local/share/kwalletd",
    ".config/kwalletrc",
    ".vnc",
    ".claude",
    ".claude.json",
    ".codex",
];
/// Key stores by the end of their name.
const STORES: [&str; 6] = ["kdbx", "p12", "pfx", "jks", "keystore", "key"];
/// Private keys by the start of their name; a `.pub` is the public half.
const KEYS: [&str; 4] = ["id_rsa", "id_dsa", "id_ecdsa", "id_ed25519"];
/// What all of them may hold together.
pub const LIMIT: u64 = 50_000_000;
/// Where they are in a setup.
pub const PREFIX: &str = "files/home/";
/// The list's file in the setups folder.
pub const LIST: &str = "own-files.json";

/// Whether `relative` is `folder` or lies below it.
pub fn within(relative: &str, folder: &str) -> bool {
    relative.strip_prefix(folder).is_some_and(|rest| rest.is_empty() || rest.starts_with('/'))
}

fn key_store(name: &str) -> bool {
    let end = name.rsplit_once('.').map(|(_, end)| end);
    let store = end.is_some_and(|end| STORES.iter().any(|known| end.eq_ignore_ascii_case(known)));
    let public = end.is_some_and(|end| end.eq_ignore_ascii_case("pub"));
    store || !public && KEYS.iter().any(|start| name.starts_with(start))
}

/// A path below home by its spelling alone: home itself, a way out of it, a `.git`, a place of `NEVER` or a key
/// store's name.
pub fn listed_private(relative: &str) -> bool {
    let odd = relative.split('/').any(|segment| matches!(segment, "" | "." | ".." | ".git"));
    odd || NEVER.iter().any(|place| within(relative, place)) || relative.rsplit('/').next().is_some_and(key_store)
}

/// The one check of a path below home, as written and with every link resolved.
#[derive(Debug)]
pub struct Check {
    home: PathBuf,
    real_home: PathBuf,
    /// Every place of `NEVER` and our own folders, as written and resolved: they may be links, and ours elsewhere.
    places: Vec<PathBuf>,
}

impl Check {
    pub fn new(disk: &Disk, dirs: &Dirs) -> std::io::Result<Check> {
        let ours = [&dirs.config, &dirs.state, &dirs.data].map(|root| root.join("andromeda"));
        let mut places = Vec::new();
        for place in NEVER.iter().map(|place| dirs.home.join(place)).chain(ours) {
            places.push(disk.canonical(&place)?);
            places.push(place);
        }
        Ok(Check { home: dirs.home.clone(), real_home: disk.canonical(&dirs.home)?, places })
    }

    pub fn private(&self, disk: &Disk, relative: &str) -> std::io::Result<bool> {
        if listed_private(relative) {
            return Ok(true);
        }
        let written = self.home.join(relative);
        let resolved = disk.canonical(&written)?;
        let below = resolved.strip_prefix(&self.real_home).ok().and_then(Path::to_str);
        let inside = |place: &PathBuf| written.starts_with(place) || resolved.starts_with(place);
        Ok(below.is_none_or(listed_private) || self.places.iter().any(inside))
    }
}

/// The entry of `list` a file below home belongs to, the closest one; a file of no entry stands for itself.
pub fn entry_of<'a>(list: &'a [String], relative: &'a str) -> &'a str {
    let holding = list.iter().filter(|entry| within(relative, entry));
    holding.max_by_key(|entry| entry.len()).map_or(relative, String::as_str)
}

/// `text` (`~/x`, an absolute path, or one from `cwd`) as a path below home, by its spelling.
pub fn below_home(dirs: &Dirs, cwd: &Path, text: &str) -> Option<String> {
    let path = match text.strip_prefix('~') {
        Some("") => dirs.home.clone(),
        Some(rest) if rest.starts_with('/') => dirs.home.join(rest.trim_start_matches('/')),
        Some(_) | None => cwd.join(text),
    };
    let mut plain = PathBuf::new();
    for component in path.components() {
        match component {
            Component::ParentDir => drop(plain.pop()),
            Component::CurDir => {}
            other => plain.push(other),
        }
    }
    let real = dirs.home.canonicalize().ok();
    let below = [Some(&dirs.home), real.as_ref()].into_iter().flatten().find_map(|home| plain.strip_prefix(home).ok());
    below.and_then(Path::to_str).map(str::to_owned)
}

/// "53 MB; 50 MB at most"; a size that rounds to the limit's own words is "more than 50 MB".
fn over_limit(bytes: u64) -> String {
    let (held, limit) = (size(bytes), size(LIMIT));
    if held == limit { format!("more than {limit}") } else { format!("{held}; {limit} at most") }
}

pub fn too_large(bytes: u64) -> anyhow::Error {
    let message = format!("Your own files hold {}.", over_limit(bytes));
    Fail::new("own-too-large", message, "Remove some of them from the list.").into()
}

fn damaged(file: &Path) -> anyhow::Error {
    let message = format!("{} is damaged.", file.display());
    Fail::new("damaged-setup", message, "Remove that file.").into()
}

/// The paths below home the user added; `folder` is the setups folder.
pub fn read(disk: &Disk, folder: &Path) -> Result<Vec<String>> {
    let file = folder.join(LIST);
    let Some(bytes) = disk.read(&file)? else { return Ok(Vec::new()) };
    serde_json::from_slice(&bytes).map_err(|_| damaged(&file))
}

/// One line of the list.
#[derive(Debug, Serialize)]
pub struct Entry {
    pub path: String,
    pub folder: bool,
    pub files: usize,
    pub bytes: u64,
    /// Nothing stands at the path now; it stays listed until it is removed.
    pub missing: bool,
}

#[derive(Debug, Serialize)]
pub struct Listing {
    pub entries: Vec<Entry>,
    pub left_out: Vec<LeftOut>,
    pub bytes: u64,
    pub limit: u64,
}

fn refuse(code: &'static str, message: String, hint: &'static str) -> anyhow::Error {
    Fail::new(code, message, hint).into()
}

impl Setups<'_> {
    fn write_list(&self, list: &[String]) -> Result<()> {
        Ok(self.disk.replace(&self.root.join(LIST), &serde_json::to_vec_pretty(list)?, PRIVATE)?)
    }

    /// Adds a file or folder of yours; `text` names it as `below_home` reads it.
    pub fn own_add(&self, cwd: &Path, text: &str) -> Result<()> {
        let _lock = self.lock()?;
        let outside = "Only files and folders in your home folder can be added.".to_owned();
        let relative = below_home(self.dirs, cwd, text).filter(|relative| !relative.is_empty());
        let relative = relative.ok_or_else(|| refuse("private", outside, "Choose one below your home folder."))?;
        let shown = format!("~/{relative}");
        if Check::new(self.disk, self.dirs)?.private(self.disk, &relative)? {
            let message = format!("{shown} holds private things and never travels.");
            return Err(refuse("private", message, "Choose another file or folder."));
        }
        let path = self.dirs.home.join(&relative);
        let missing = || Fail::not_found(format!("{shown} does not exist.")).into();
        let special = || refuse("special", format!("{shown} is not a normal file."), "Choose a file or folder.");
        match self.disk.below(&self.dirs.home, &relative)? {
            Below::Free { exists: true, .. } => {}
            Below::Link => {
                let message = format!("{shown} is a link or lies behind one, and links never travel.");
                return Err(refuse("link", message, "Add what it leads to."));
            }
            // A folder at the end of the path is what `below` calls in the way of a file.
            Below::Blocked(found) if found == path && self.disk.kind(&path)? == Some(Kind::Folder) => {}
            Below::Free { exists: false, .. } | Below::Blocked(_) => return Err(missing()),
            Below::Special => return Err(special()),
        }
        let mut list: BTreeSet<String> = read(self.disk, &self.root)?.into_iter().collect();
        list.insert(relative);
        let found = gather::own(self.disk, self.dirs, list.into_iter().collect(), None, false)?;
        if found.bytes > LIMIT {
            let message = format!("With {shown} your own files would hold {}.", over_limit(found.bytes));
            return Err(refuse("own-too-large", message, "Choose something smaller or remove files from the list."));
        }
        self.write_list(&found.entries)
    }

    pub fn own_remove(&self, cwd: &Path, text: &str) -> Result<()> {
        let _lock = self.lock()?;
        let mut list = read(self.disk, &self.root)?;
        let relative = below_home(self.dirs, cwd, text);
        let before = list.len();
        list.retain(|entry| Some(entry) != relative.as_ref());
        if list.len() == before {
            return Err(Fail::not_found(format!("{text} is not in the list.")).into());
        }
        self.write_list(&list)
    }

    /// The list with what each entry holds now.
    pub fn own_list(&self) -> Result<Listing> {
        let list = read(self.disk, &self.root)?;
        let found = gather::own(self.disk, self.dirs, list, None, false)?;
        let mut entries: Vec<Entry> = found
            .entries
            .iter()
            .map(|entry| {
                let folder = self.dirs.home.join(entry).is_dir();
                let missing = found.left_out.iter().any(|left| {
                    left.reason == Reason::Missing && left.path.strip_prefix(PREFIX) == Some(entry.as_str())
                });
                Entry { path: format!("~/{entry}"), folder, files: 0, bytes: 0, missing }
            })
            .collect();
        for (relative, size) in &found.sizes {
            let entry = entry_of(&found.entries, relative);
            if let Some(line) = found.entries.iter().position(|one| one == entry).and_then(|at| entries.get_mut(at)) {
                line.files += 1;
                line.bytes += size;
            }
        }
        Ok(Listing { entries, left_out: found.left_out, bytes: found.bytes, limit: LIMIT })
    }
}
