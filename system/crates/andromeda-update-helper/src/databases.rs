//! The package databases of one update. It syncs a copy next to the system's own, as `checkupdates` does, and takes it
//! over right before its first change. An update that ends before that, with a question or an error, leaves the
//! system's databases at the state the installed packages came from: the next app install must not resolve against
//! newer ones, which would be a partial upgrade.
//!
//! The copy only plans and downloads. Its packages go in through the system's own folder: libalpm unpacks a package's
//! records without following a link, and would put a new folder in the place of the copy's link to `local`.

use std::fs::{self, File};
use std::io::ErrorKind;
use std::path::{Path, PathBuf};
use std::time::SystemTime;

use anyhow::{Context, Result};

/// In the database folder.
const DIR: &str = "andromeda-update";
const SYNC: &str = "sync";
/// The system's sync databases from before the copy took their place, until the update changes its first package.
const OLD: &str = "old";
/// The same once they are not wanted back.
const DONE: &str = "done";

/// A database folder with the system's installed packages and a copy of its sync databases. When dropped it is gone,
/// and the system has its old databases again unless the update has started.
pub struct Databases(PathBuf);

impl Databases {
    /// The caller holds the lock of `dbpath`. A sync of the copy downloads only what changed.
    pub fn copy_of(dbpath: &Path) -> Result<Self> {
        discard(dbpath)?;
        let this = Self(dbpath.to_owned());
        fs::create_dir(this.path()).context("a copy of the package databases")?;
        std::os::unix::fs::symlink("../local", this.path().join("local"))?;
        copy_all(&dbpath.join(SYNC), &this.path().join(SYNC)).context("a copy of the package databases")?;
        Ok(this)
    }

    pub fn path(&self) -> PathBuf {
        self.0.join(DIR)
    }

    /// Makes the copy the system's databases. Until `started` they can go back.
    pub fn take(&self) -> Result<()> {
        let (dir, system) = (self.path(), self.0.join(SYNC));
        let part = dir.join("old.part");
        copy_all(&system, &part)?;
        fs::rename(&part, dir.join(OLD))?;
        File::open(&dir)?.sync_all()?;
        copy_all(&dir.join(SYNC), &system)
    }

    /// The system's databases stay as they are now.
    pub fn keep(&self) -> Result<()> {
        started(&self.0)
    }
}

impl Drop for Databases {
    fn drop(&mut self) {
        if let Err(e) = put_back(&self.0).and_then(|()| discard(&self.0)) {
            log::warn!("the copy of the package databases stays: {e:#}");
        }
    }
}

/// When a copy that is still there was made; its update took pacman's lock right before.
pub fn since(dbpath: &Path) -> Option<SystemTime> {
    fs::symlink_metadata(dbpath.join(DIR).join("local")).and_then(|m| m.modified()).ok()
}

/// Removes a copy. Its link to the installed packages goes, never what is behind it.
pub fn discard(dbpath: &Path) -> Result<()> {
    match fs::remove_dir_all(dbpath.join(DIR)) {
        Err(e) if e.kind() != ErrorKind::NotFound => Err(e).context("an old copy of the package databases"),
        _ => Ok(()),
    }
}

/// The update changes its first package next: the databases it took stay.
pub fn started(dbpath: &Path) -> Result<()> {
    let dir = dbpath.join(DIR);
    fs::rename(dir.join(OLD), dir.join(DONE))?;
    File::open(&dir)?.sync_all()?;
    Ok(())
}

/// Gives the system the databases from before an update that took them and then changed no package. Can be repeated.
pub fn put_back(dbpath: &Path) -> Result<()> {
    let (dir, system) = (dbpath.join(DIR), dbpath.join(SYNC));
    let (new, old) = (dir.join(SYNC), dir.join(OLD));
    if !old.exists() {
        return Ok(());
    }
    for name in databases(&new)? {
        let here = system.join(&name);
        // One of another time is from a sync by somebody else since then.
        if modified(&here) != modified(&new.join(&name)) {
            continue;
        }
        let before = old.join(&name);
        if before.exists() { copy(&before, &here) } else { fs::remove_file(&here) }
            .with_context(|| here.display().to_string())?;
    }
    Ok(())
}

fn modified(file: &Path) -> Option<SystemTime> {
    fs::metadata(file).and_then(|m| m.modified()).ok()
}

/// The sync databases of one folder into another, durable before it returns.
fn copy_all(from: &Path, to: &Path) -> Result<()> {
    fs::create_dir_all(to)?;
    for name in databases(from)? {
        copy(&from.join(&name), &to.join(&name)).with_context(|| to.join(&name).display().to_string())?;
    }
    File::open(to)?.sync_all()?;
    Ok(())
}

/// With its time, which tells the next sync whether the server has a newer one.
fn copy(from: &Path, to: &Path) -> std::io::Result<()> {
    let mut part = to.as_os_str().to_owned();
    part.push(".part");
    fs::copy(from, &part)?;
    let file = File::options().write(true).open(&part)?;
    file.set_modified(fs::metadata(from)?.modified()?)?;
    file.sync_all()?;
    fs::rename(&part, to)
}

/// The names of the sync databases in `dir` and of their signatures.
fn databases(dir: &Path) -> Result<Vec<String>> {
    let entries = match fs::read_dir(dir) {
        Err(e) if e.kind() == ErrorKind::NotFound => return Ok(Vec::new()),
        entries => entries.with_context(|| dir.display().to_string())?,
    };
    let database = |name: &String| {
        let name = Path::new(name.strip_suffix(".sig").unwrap_or(name));
        name.extension().is_some_and(|end| end == "db")
    };
    let mut names = Vec::new();
    for entry in entries {
        names.extend(entry?.file_name().into_string().ok().filter(database));
    }
    Ok(names)
}
