//! The list file, `$XDG_STATE_HOME/andromeda/proxy/list.json`. It never holds a password.

use std::collections::HashSet;
use std::fs::{self, File};
use std::io::{self, Write as _};
use std::path::{Path, PathBuf};

use serde::{Deserialize, Serialize};

use crate::address;
use crate::route::{Choice, Pattern};

#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "kebab-case")]
pub enum Kind {
    Http,
    Https,
    Socks5,
    #[serde(rename = "setup-file")]
    Setup,
    /// No proxy: the network it names goes direct.
    Direct,
}

impl Kind {
    pub fn name(self) -> &'static str {
        match self {
            Self::Http => "http",
            Self::Https => "https",
            Self::Socks5 => "socks5",
            Self::Setup => "setup-file",
            Self::Direct => "direct",
        }
    }

    pub fn from_name(name: &str) -> Option<Self> {
        [Self::Http, Self::Https, Self::Socks5, Self::Setup, Self::Direct].into_iter().find(|kind| kind.name() == name)
    }
}

#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
pub struct Entry {
    pub id: String,
    pub name: String,
    /// `host:port`, the URL of a setup file, or empty for `direct`.
    pub address: String,
    pub kind: Kind,
    /// `NetworkManager` connection UUIDs; empty is every network.
    pub networks: Vec<String>,
    pub direct: Vec<String>,
    pub user: String,
    pub on: bool,
    /// The proxies that may get the password, as `http://host:port`, `https://…` or `socks5://…`.
    pub signs_in: Vec<String>,
}

/// What is wrong with an entry, in words for the user.
pub fn check(entry: &Entry) -> Result<(), String> {
    let text = |value: &str| value.len() <= 200 && !value.chars().any(char::is_control);
    if entry.name.trim().is_empty() || !text(&entry.name) {
        return Err("a proxy needs a name of at most 200 characters".into());
    }
    if entry.kind == Kind::Direct {
        if !entry.address.is_empty() {
            return Err("going direct has no address".into());
        }
    } else {
        let parsed = address::parse(&entry.address, Some(entry.kind)).map_err(|e| e.to_string())?;
        if parsed.address != entry.address || parsed.user.is_some() {
            return Err("the address is not in its stored form".into());
        }
    }
    if entry.networks.len() > 100 || entry.networks.iter().any(|n| n.is_empty() || !text(n)) {
        return Err("a network is not valid".into());
    }
    if entry.direct.len() > 1000 || entry.direct.iter().any(|p| Pattern::parse(p).is_none()) {
        return Err("\"Go directly to\" takes names like host, *.example.com, 10.0.0.0/8".into());
    }
    if !address::valid_user(&entry.user) {
        return Err("the sign-in name cannot hold a colon".into());
    }
    let proxy = |key: &String| Choice::from_key(key).and_then(|c| c.key()).as_ref() == Some(key);
    if !entry.signs_in.iter().all(proxy) || (entry.kind == Kind::Direct && !entry.signs_in.is_empty()) {
        return Err("a proxy that may get the password is not valid".into());
    }
    Ok(())
}

const VERSION: u32 = 1;
const NAME: &str = "list.json";

#[derive(Deserialize)]
struct Version {
    version: u32,
}

#[derive(Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
struct Stored {
    version: u32,
    proxies: Vec<Entry>,
}

/// Why the list file was moved out of the way.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Problem {
    Newer,
    Broken,
}

impl Problem {
    pub fn name(self) -> &'static str {
        match self {
            Self::Newer => "newer",
            Self::Broken => "broken",
        }
    }
}

/// Names the problem until a list is saved again: a service that exits and starts over still knows it.
const NOTE: &str = "list.problem";

#[derive(Debug, PartialEq, Eq)]
pub struct Loaded {
    pub entries: Vec<Entry>,
    pub problem: Option<Problem>,
    /// Where this load moved the file to.
    pub moved: Option<PathBuf>,
}

fn read(bytes: &[u8]) -> Option<Result<Vec<Entry>, ()>> {
    if serde_json::from_slice::<Version>(bytes).ok()?.version > VERSION {
        return Some(Err(()));
    }
    let stored: Stored = serde_json::from_slice(bytes).ok()?;
    let mut ids = HashSet::new();
    let valid = stored.version == VERSION
        && stored.proxies.iter().all(|e| !e.id.is_empty() && ids.insert(&e.id) && check(e).is_ok());
    valid.then_some(Ok(stored.proxies))
}

/// What an earlier load noted, while no list was saved since.
fn noted(dir: &Path) -> io::Result<Option<Problem>> {
    match fs::read(dir.join(NOTE)) {
        Ok(note) => Ok([Problem::Newer, Problem::Broken].into_iter().find(|p| p.name().as_bytes() == note)),
        Err(e) if e.kind() == io::ErrorKind::NotFound => Ok(None),
        Err(e) => Err(e),
    }
}

/// The stored list, empty without a file. A file this version cannot read is renamed, never written over.
pub fn load(dir: &Path) -> io::Result<Loaded> {
    let path = dir.join(NAME);
    let bytes = match fs::read(&path) {
        Ok(bytes) => bytes,
        Err(e) if e.kind() == io::ErrorKind::NotFound => {
            return Ok(Loaded { entries: Vec::new(), problem: noted(dir)?, moved: None });
        }
        Err(e) => return Err(e),
    };
    let problem = match read(&bytes) {
        Some(Ok(entries)) => return Ok(Loaded { entries, problem: None, moved: None }),
        Some(Err(())) => Problem::Newer,
        None => Problem::Broken,
    };
    let mut number = 1;
    let aside = loop {
        let aside = dir.join(format!("{NAME}.{}-{number}", problem.name()));
        if !aside.try_exists()? {
            break aside;
        }
        number += 1;
    };
    // Noted first: a crash before the rename meets the same file again.
    replace(dir, NOTE, problem.name().as_bytes(), 0o600)?;
    fs::rename(&path, &aside)?;
    Ok(Loaded { entries: Vec::new(), problem: Some(problem), moved: Some(aside) })
}

/// Replaces `dir/name` in one step, so a crash leaves the old file or the new one.
pub fn replace(dir: &Path, name: &str, bytes: &[u8], mode: u32) -> io::Result<()> {
    use std::os::unix::fs::PermissionsExt as _;
    let mut new = tempfile::NamedTempFile::new_in(dir)?;
    new.as_file().set_permissions(fs::Permissions::from_mode(mode))?;
    new.write_all(bytes)?;
    new.as_file().sync_all()?;
    new.persist(dir.join(name))?;
    File::open(dir)?.sync_all()
}

pub fn save(dir: &Path, entries: &[Entry]) -> io::Result<()> {
    let stored = Stored { version: VERSION, proxies: entries.to_vec() };
    replace(dir, NAME, &serde_json::to_vec_pretty(&stored)?, 0o600)
}

#[cfg(test)]
#[allow(clippy::unwrap_used)]
mod tests {
    use std::os::unix::fs::PermissionsExt as _;

    use super::*;

    fn entry(id: &str) -> Entry {
        Entry {
            id: id.into(),
            name: "Office".into(),
            address: "proxy:8080".into(),
            kind: Kind::Http,
            networks: vec!["uuid".into()],
            direct: vec!["*.office.example".into()],
            user: "me".into(),
            on: true,
            signs_in: vec!["http://proxy:8080".into()],
        }
    }

    #[test]
    fn a_list_round_trips_and_a_cut_write_leaves_the_old_one() {
        let dir = tempfile::tempdir().unwrap();
        assert_eq!(load(dir.path()).unwrap(), Loaded { entries: Vec::new(), problem: None, moved: None });
        save(dir.path(), &[entry("a")]).unwrap();
        let mode = fs::metadata(dir.path().join(NAME)).unwrap().permissions().mode();
        assert_eq!(mode & 0o777, 0o600);
        // What a crash in the middle of `save` leaves: part of a new file under another name.
        fs::write(dir.path().join(".tmpAbC123"), b"{\"version\":1,\"prox").unwrap();
        assert_eq!(load(dir.path()).unwrap(), Loaded { entries: vec![entry("a")], problem: None, moved: None });
        save(dir.path(), &[entry("a"), entry("b")]).unwrap();
        assert_eq!(load(dir.path()).unwrap().entries.len(), 2);
    }

    #[test]
    fn a_newer_or_broken_file_is_kept_aside() {
        let newer = br#"{"version":2,"proxies":[],"extra":true}"#.to_vec();
        let mut doubled = serde_json::to_value(Stored { version: 1, proxies: vec![entry("a"), entry("a")] }).unwrap();
        let broken = [b"{\"version\":1,".to_vec(), serde_json::to_vec(&doubled).unwrap(), {
            doubled["proxies"] = serde_json::json!([{ "id": "a" }]);
            serde_json::to_vec(&doubled).unwrap()
        }];
        let dir = tempfile::tempdir().unwrap();
        for (number, bytes, kind) in std::iter::once((1, &newer, "newer"))
            .chain(broken.iter().enumerate().map(|(i, bytes)| (i + 1, bytes, "broken")))
        {
            fs::write(dir.path().join(NAME), bytes).unwrap();
            let loaded = load(dir.path()).unwrap();
            let kept = dir.path().join(format!("{NAME}.{kind}-{number}"));
            assert!(loaded.entries.is_empty());
            assert_eq!(loaded.problem.map(Problem::name), Some(kind));
            assert_eq!(loaded.moved.as_deref(), Some(kept.as_path()));
            let later = load(dir.path()).unwrap();
            assert_eq!((later.problem.map(Problem::name), later.moved), (Some(kind), None), "still told");
            save(dir.path(), &[entry("b")]).unwrap();
            assert_eq!(load(dir.path()).unwrap().problem, None, "a saved list ends it");
            assert_eq!(&fs::read(kept).unwrap(), bytes);
            fs::remove_file(dir.path().join(NAME)).unwrap();
        }
    }
}
