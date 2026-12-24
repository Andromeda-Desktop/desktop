//! Every file operation of apply, undo and recovery, each behind a hook that tests use to stop or fail it.

use rustix::fs::{Access, FlockOperation};
use std::fs::{DirBuilder, File, OpenOptions};
use std::io::{self, Write};
use std::os::unix::fs::{DirBuilderExt, OpenOptionsExt, PermissionsExt};
use std::path::{Path, PathBuf};
use std::time::{Duration, Instant};

const MAX_LINKS: usize = 40;
const NEW_FILE: u32 = 0o644;
const NEW_FOLDER: u32 = 0o755;

/// Runs before each operation; an error stands for that operation failing.
type Hook = Box<dyn Fn(&str, &Path) -> io::Result<()>>;

#[derive(Default)]
pub struct Disk {
    hook: Option<Hook>,
}

impl std::fmt::Debug for Disk {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        f.write_str("Disk")
    }
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Kind {
    File,
    Folder,
    Other,
}

fn missing(error: &io::Error) -> bool {
    error.kind() == io::ErrorKind::NotFound
}

/// Adds the operation and the path, which the plain error does not name.
fn named<T>(result: io::Result<T>, what: &str, path: &Path) -> io::Result<T> {
    result.map_err(|e| io::Error::new(e.kind(), format!("cannot {what} {}: {e}", path.display())))
}

fn parent(path: &Path) -> &Path {
    path.parent().filter(|p| !p.as_os_str().is_empty()).unwrap_or(Path::new("."))
}

/// A name beside `path` that readers of its folder skip.
fn beside(path: &Path) -> PathBuf {
    let leaf = path.file_name().unwrap_or_default().to_string_lossy();
    path.with_file_name(format!(".{leaf}.andromeda-setup-tmp"))
}

impl Disk {
    pub fn with_hook(hook: impl Fn(&str, &Path) -> io::Result<()> + 'static) -> Disk {
        Disk { hook: Some(Box::new(hook)) }
    }

    fn step(&self, what: &str, path: &Path) -> io::Result<()> {
        self.hook.as_ref().map_or(Ok(()), |hook| hook(what, path))
    }

    /// `None` when there is nothing at `path`; a link is followed.
    pub fn read(&self, path: &Path) -> io::Result<Option<Vec<u8>>> {
        self.step("read", path)?;
        match std::fs::read(path) {
            Ok(bytes) => Ok(Some(bytes)),
            Err(e) if missing(&e) => Ok(None),
            Err(e) => named(Err(e), "read", path),
        }
    }

    /// The target of the link at `path`, `None` when there is nothing there.
    pub fn link_target(&self, path: &Path) -> io::Result<Option<PathBuf>> {
        self.step("readlink", path)?;
        match std::fs::read_link(path) {
            Ok(target) => Ok(Some(target)),
            Err(e) if missing(&e) => Ok(None),
            Err(e) => named(Err(e), "read the link", path),
        }
    }

    /// The names in a folder, sorted; none when the folder is absent.
    pub fn list(&self, dir: &Path) -> io::Result<Vec<String>> {
        self.step("list", dir)?;
        let entries = match std::fs::read_dir(dir) {
            Ok(entries) => entries,
            Err(e) if missing(&e) => return Ok(Vec::new()),
            Err(e) => return named(Err(e), "list", dir),
        };
        let mut names = Vec::new();
        for entry in entries {
            names.push(named(entry, "list", dir)?.file_name().to_string_lossy().into_owned());
        }
        names.sort();
        Ok(names)
    }

    /// What stands at `path` itself; a link is `Other`.
    pub fn kind(&self, path: &Path) -> io::Result<Option<Kind>> {
        self.step("stat", path)?;
        match std::fs::symlink_metadata(path) {
            Ok(meta) if meta.is_file() => Ok(Some(Kind::File)),
            Ok(meta) if meta.is_dir() => Ok(Some(Kind::Folder)),
            Ok(_) => Ok(Some(Kind::Other)),
            Err(e) if missing(&e) => Ok(None),
            Err(e) => named(Err(e), "look at", path),
        }
    }

    /// The path a chain of links leads to, which need not exist.
    pub fn real(&self, path: &Path) -> io::Result<PathBuf> {
        self.step("resolve", path)?;
        let mut path = path.to_owned();
        for _ in 0..MAX_LINKS {
            match std::fs::symlink_metadata(&path) {
                Ok(meta) if meta.file_type().is_symlink() => {
                    let target = named(std::fs::read_link(&path), "read the link", &path)?;
                    path = parent(&path).join(target);
                }
                Ok(_) => return Ok(path),
                Err(e) if missing(&e) => return Ok(path),
                Err(e) => return named(Err(e), "look at", &path),
            }
        }
        named(Err(io::Error::other("too many links")), "follow", &path)
    }

    pub fn writable(&self, path: &Path) -> io::Result<bool> {
        self.step("access", path)?;
        Ok(rustix::fs::access(path, Access::WRITE_OK).is_ok())
    }

    /// Creates `dir` and every folder above it that is missing.
    pub fn make_folders(&self, dir: &Path, mode: u32) -> io::Result<()> {
        if self.kind(dir)?.is_some() {
            return Ok(());
        }
        if let Some(above) = dir.parent().filter(|p| !p.as_os_str().is_empty()) {
            self.make_folders(above, mode)?;
        }
        self.step("mkdir", dir)?;
        match DirBuilder::new().mode(mode).create(dir) {
            Ok(()) => Ok(()),
            Err(e) if e.kind() == io::ErrorKind::AlreadyExists => Ok(()),
            Err(e) => named(Err(e), "create the folder", dir),
        }
    }

    fn sync_folder(&self, dir: &Path) -> io::Result<()> {
        self.step("fsync folder", dir)?;
        named(File::open(dir).and_then(|file| file.sync_all()), "sync", dir)
    }

    /// Creates or empties `path`, writes and syncs it.
    pub fn write(&self, path: &Path, bytes: &[u8], mode: u32) -> io::Result<()> {
        self.step("create", path)?;
        let opened = OpenOptions::new().write(true).create(true).truncate(true).mode(mode).open(path);
        let mut file = named(opened, "create", path)?;
        named(file.set_permissions(std::fs::Permissions::from_mode(mode)), "set the mode of", path)?;
        self.step("write", path)?;
        named(file.write_all(bytes), "write", path)?;
        self.step("fsync", path)?;
        named(file.sync_all(), "sync", path)
    }

    fn rename(&self, from: &Path, to: &Path) -> io::Result<()> {
        self.step("rename", to)?;
        named(std::fs::rename(from, to), "replace", to)
    }

    /// Writes beside `path`, syncs and renames: the file is the old or the new one, never a part.
    pub fn replace(&self, path: &Path, bytes: &[u8], mode: u32) -> io::Result<()> {
        let temporary = beside(path);
        self.remove(&temporary)?;
        self.write(&temporary, bytes, mode)?;
        self.rename(&temporary, path)?;
        self.sync_folder(parent(path))
    }

    /// Removes a file or a link; nothing there is fine.
    pub fn remove(&self, path: &Path) -> io::Result<()> {
        self.step("unlink", path)?;
        match std::fs::remove_file(path) {
            Ok(()) => Ok(()),
            Err(e) if missing(&e) => Ok(()),
            Err(e) => named(Err(e), "remove", path),
        }
    }

    /// Removes and syncs the folder, so that the removal stays.
    pub fn remove_synced(&self, path: &Path) -> io::Result<()> {
        self.remove(path)?;
        match self.kind(parent(path))? {
            Some(_) => self.sync_folder(parent(path)),
            None => Ok(()),
        }
    }

    pub fn remove_tree(&self, dir: &Path) -> io::Result<()> {
        match self.kind(dir)? {
            None => return Ok(()),
            Some(Kind::File | Kind::Other) => return self.remove(dir),
            Some(Kind::Folder) => {}
        }
        for name in self.list(dir)? {
            self.remove_tree(&dir.join(name))?;
        }
        self.step("rmdir", dir)?;
        match std::fs::remove_dir(dir) {
            Ok(()) => Ok(()),
            Err(e) if missing(&e) => Ok(()),
            Err(e) => named(Err(e), "remove", dir),
        }
    }

    /// Points the link at `path` to `target` in one rename.
    pub fn link(&self, target: &str, path: &Path) -> io::Result<()> {
        let temporary = beside(path);
        self.remove(&temporary)?;
        self.step("symlink", &temporary)?;
        named(std::os::unix::fs::symlink(target, &temporary), "link", path)?;
        self.rename(&temporary, path)?;
        self.sync_folder(parent(path))
    }

    /// Makes `path` hold `wanted`, or be absent. A link is followed: the file it leads to changes, never the link.
    pub fn install(&self, path: &Path, wanted: Option<&[u8]>) -> io::Result<()> {
        let target = self.real(path)?;
        let temporary = beside(&target);
        if self.kind(parent(&target))?.is_some() {
            self.remove(&temporary)?;
        }
        if self.read(&target)?.as_deref() == wanted {
            // An earlier run may have stopped between its rename and this sync.
            return match self.kind(parent(&target))? {
                Some(_) => self.sync_folder(parent(&target)),
                None => Ok(()),
            };
        }
        let Some(bytes) = wanted else { return self.remove_synced(&target) };
        self.make_folders(parent(&target), NEW_FOLDER)?;
        let mode = match std::fs::metadata(&target) {
            Ok(meta) => meta.permissions().mode() & 0o7777,
            Err(e) if missing(&e) => NEW_FILE,
            Err(e) => return named(Err(e), "look at", &target),
        };
        self.write(&temporary, bytes, mode)?;
        self.rename(&temporary, &target)?;
        self.sync_folder(parent(&target))
    }

    /// Makes everything written to the filesystem of `dir` durable.
    pub fn sync_filesystem(&self, dir: &Path) -> io::Result<()> {
        self.step("syncfs", dir)?;
        let file = named(File::open(dir), "open", dir)?;
        named(rustix::fs::syncfs(&file).map_err(io::Error::from), "sync", dir)
    }

    /// An exclusive lock on `path`, held while the file is open. `None` when another run keeps it past `wait`.
    pub fn lock(&self, path: &Path, wait: Duration) -> io::Result<Option<File>> {
        self.step("lock", path)?;
        let opened = OpenOptions::new().write(true).create(true).truncate(false).mode(0o600).open(path);
        let file = named(opened, "open", path)?;
        let until = Instant::now() + wait;
        loop {
            match rustix::fs::flock(&file, FlockOperation::NonBlockingLockExclusive) {
                Ok(()) => return Ok(Some(file)),
                Err(rustix::io::Errno::WOULDBLOCK) if Instant::now() < until => {
                    std::thread::sleep(Duration::from_millis(20));
                }
                Err(rustix::io::Errno::WOULDBLOCK) => return Ok(None),
                Err(e) => return named(Err(e.into()), "lock", path),
            }
        }
    }
}
