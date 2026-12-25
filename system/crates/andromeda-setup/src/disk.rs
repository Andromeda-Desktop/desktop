//! Every file operation of apply, undo and recovery, each behind a hook that tests use to stop or fail it.

use rustix::fs::{Access, FlockOperation};
use std::collections::VecDeque;
use std::ffi::OsString;
use std::fs::{DirBuilder, File, OpenOptions};
use std::io::{self, Write};
use std::os::unix::fs::{DirBuilderExt, OpenOptionsExt, PermissionsExt};
use std::path::{Path, PathBuf};
use std::time::{Duration, Instant};

const MAX_LINKS: usize = 40;
const NEW_FILE: u32 = 0o644;
const NEW_FOLDER: u32 = 0o755;
const OWNER_RUNS: u32 = 0o100;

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

/// What stands on the way to a file of the user's below home, walked without following a link.
#[derive(Debug, Clone, PartialEq, Eq)]
pub enum Below {
    /// Nothing or a plain file at the end; `missing` are the folders above it that are not there, outermost first.
    Free {
        exists: bool,
        missing: Vec<String>,
    },
    Link,
    Special,
    /// A file where a folder should be, or a folder where the file should be.
    Blocked(PathBuf),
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

    pub(crate) fn step(&self, what: &str, path: &Path) -> io::Result<()> {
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

    /// `path` with every link on it followed, also in the middle and when what a link leads to is not there.
    pub fn canonical(&self, path: &Path) -> io::Result<PathBuf> {
        self.step("resolve", path)?;
        let mut left: VecDeque<OsString> = path.components().map(|c| c.as_os_str().to_owned()).collect();
        let mut done = PathBuf::new();
        let mut links = 0;
        while let Some(name) = left.pop_front() {
            if name == ".." {
                done.pop();
                continue;
            }
            // A root name replaces what is done.
            let next = done.join(&name);
            match std::fs::symlink_metadata(&next) {
                Ok(meta) if meta.file_type().is_symlink() => {
                    links += 1;
                    if links > MAX_LINKS {
                        return named(Err(io::Error::other("too many links")), "follow", path);
                    }
                    let target = named(std::fs::read_link(&next), "read the link", &next)?;
                    for component in target.components().rev() {
                        left.push_front(component.as_os_str().to_owned());
                    }
                }
                Ok(_) => done = next,
                Err(e) if missing(&e) || e.kind() == io::ErrorKind::NotADirectory => done = next,
                Err(e) => return named(Err(e), "look at", &next),
            }
        }
        Ok(done)
    }

    /// What stands on the way to `relative` below `home`; `home` itself may be a link.
    pub fn below(&self, home: &Path, relative: &str) -> io::Result<Below> {
        let mut path = home.to_owned();
        let mut absent = Vec::new();
        let mut walked = String::new();
        let mut segments = relative.split('/').peekable();
        while let Some(segment) = segments.next() {
            path.push(segment);
            if !walked.is_empty() {
                walked.push('/');
            }
            walked.push_str(segment);
            let last = segments.peek().is_none();
            self.step("stat", &path)?;
            match std::fs::symlink_metadata(&path) {
                Ok(meta) if meta.file_type().is_symlink() => return Ok(Below::Link),
                Ok(meta) if meta.is_dir() && !last => {}
                Ok(meta) if meta.is_file() && last => return Ok(Below::Free { exists: true, missing: absent }),
                Ok(meta) if meta.is_dir() || meta.is_file() => return Ok(Below::Blocked(path)),
                Ok(_) => return Ok(Below::Special),
                Err(e) if missing(&e) => {
                    if !last {
                        absent.push(walked.clone());
                    }
                }
                Err(e) => return named(Err(e), "look at", &path),
            }
        }
        Ok(Below::Free { exists: false, missing: absent })
    }

    /// Whether the owner may run the file at `path`; a link is followed.
    pub fn executable(&self, path: &Path) -> io::Result<bool> {
        self.step("stat", path)?;
        match std::fs::metadata(path) {
            Ok(meta) => Ok(meta.permissions().mode() & OWNER_RUNS != 0),
            Err(e) if missing(&e) => Ok(false),
            Err(e) => named(Err(e), "look at", path),
        }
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
        self.install_at(&target, wanted, None)
    }

    /// As `install` for a file of the user's at `relative` below `home`, with that execute bit. Nothing is written
    /// through a link: `false` when a link or something else is in the way. Removing it takes the folders of `made`
    /// with it that are empty then.
    pub fn install_own(
        &self,
        home: &Path,
        relative: &str,
        wanted: Option<(&[u8], bool)>,
        made: &[String],
    ) -> io::Result<bool> {
        if !matches!(self.below(home, relative)?, Below::Free { .. }) {
            return Ok(false);
        }
        self.install_at(&home.join(relative), wanted.map(|(bytes, _)| bytes), wanted.map(|(_, runs)| runs))?;
        if wanted.is_none() {
            for folder in made.iter().rev() {
                self.remove_empty(&home.join(folder))?;
            }
        }
        Ok(true)
    }

    /// `runs` sets the owner's execute bit; `None` leaves the mode as it is.
    fn install_at(&self, target: &Path, wanted: Option<&[u8]>, runs: Option<bool>) -> io::Result<()> {
        let temporary = beside(target);
        if self.kind(parent(target))?.is_some() {
            self.remove(&temporary)?;
        }
        let mut holds = self.read(target)?.as_deref() == wanted;
        if let Some(runs) = runs.filter(|_| holds && wanted.is_some()) {
            holds = self.executable(target)? == runs;
        }
        if holds {
            // An earlier run may have stopped between its rename and this sync.
            return match self.kind(parent(target))? {
                Some(_) => self.sync_folder(parent(target)),
                None => Ok(()),
            };
        }
        let Some(bytes) = wanted else { return self.remove_synced(target) };
        self.make_folders(parent(target), NEW_FOLDER)?;
        let mut mode = match std::fs::metadata(target) {
            Ok(meta) => meta.permissions().mode() & 0o7777,
            Err(e) if missing(&e) => NEW_FILE,
            Err(e) => return named(Err(e), "look at", target),
        };
        if let Some(runs) = runs {
            mode = if runs { mode | OWNER_RUNS } else { mode & !OWNER_RUNS };
        }
        self.write(&temporary, bytes, mode)?;
        self.rename(&temporary, target)?;
        self.sync_folder(parent(target))
    }

    /// Removes a folder when nothing is in it.
    fn remove_empty(&self, dir: &Path) -> io::Result<()> {
        self.step("rmdir", dir)?;
        match std::fs::remove_dir(dir) {
            Ok(()) => {}
            Err(e) if e.kind() == io::ErrorKind::DirectoryNotEmpty => return Ok(()),
            // Gone already; the folder above is still synced.
            Err(e) if missing(&e) || e.kind() == io::ErrorKind::NotADirectory => {}
            Err(e) => return named(Err(e), "remove", dir),
        }
        match self.kind(parent(dir))? {
            Some(_) => self.sync_folder(parent(dir)),
            None => Ok(()),
        }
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
