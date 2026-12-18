//! Storage scan (Files "Storage" page): bytes on disk per category, the largest folders, and clean-up candidates.
//! Runs as a job on a blocking worker; the folder sizes stay cached so drill-down needs no second walk.

use std::collections::{HashMap, HashSet};
use std::ffi::{OsStr, OsString};
use std::os::fd::OwnedFd;
use std::os::unix::ffi::OsStrExt;
use std::os::unix::fs::MetadataExt;
use std::path::{Component, Path, PathBuf};
use std::sync::atomic::{AtomicBool, AtomicU64, Ordering};
use std::sync::{Condvar, LazyLock, Mutex, PoisonError};
use std::time::{Duration, SystemTime, UNIX_EPOCH};
use std::{fs, io};

use rustix::fs::{AtFlags, CWD, Dir, FileType, Mode, OFlags, ResolveFlags, mkdirat, openat, openat2, statat, unlinkat};
use rustix::io::Errno;
use serde::{Deserialize, Serialize};

use crate::ops::{Control, OpError, OpResult, UndoStep};
use crate::trash;

/// A scan younger than this is reused.
const CACHE_AGE: Duration = Duration::from_secs(600);
const LARGEST: usize = 10;
/// A folder whose biggest subfolder holds this share of it is shown as that subfolder (Steam, not .local).
const DOMINANT: f64 = 0.6;
const OLD_DOWNLOAD: Duration = Duration::from_secs(90 * 24 * 3600);
const MAX_OLD_ITEMS: usize = 500;
/// How often the scan reports progress and looks for a cancel.
const PROGRESS_TICK: Duration = Duration::from_millis(100);

#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub enum Category {
    Apps,
    Documents,
    Pictures,
    Videos,
    Music,
    Archives,
    Caches,
    Other,
}

impl Category {
    pub const ALL: [Self; 8] = [
        Self::Apps,
        Self::Documents,
        Self::Pictures,
        Self::Videos,
        Self::Music,
        Self::Archives,
        Self::Caches,
        Self::Other,
    ];

    pub fn name(self) -> &'static str {
        match self {
            Self::Apps => "Apps and system",
            Self::Documents => "Documents",
            Self::Pictures => "Pictures",
            Self::Videos => "Videos",
            Self::Music => "Music",
            Self::Archives => "Archives",
            Self::Caches => "Caches",
            Self::Other => "Other",
        }
    }
}

/// The category of one file: caches and app data by place, the rest by extension.
pub fn category(path: &Path, home: &Path) -> Category {
    if let Ok(rel) = path.strip_prefix(home) {
        let first = rel.components().next().map(|c| c.as_os_str().to_string_lossy().into_owned()).unwrap_or_default();
        match first.as_str() {
            ".local" | ".var" | ".steam" | ".cargo" | ".rustup" | ".npm" | ".config" => return Category::Apps,
            _ => {}
        }
    } else {
        return Category::Apps;
    }
    let ext = path.extension().map(|e| e.to_string_lossy().to_ascii_lowercase()).unwrap_or_default();
    match ext.as_str() {
        "pdf" | "doc" | "docx" | "odt" | "ods" | "odp" | "xls" | "xlsx" | "ppt" | "pptx" | "txt" | "md" | "rtf"
        | "epub" | "csv" | "tex" => Category::Documents,
        "jpg" | "jpeg" | "png" | "gif" | "webp" | "heic" | "heif" | "avif" | "jxl" | "tif" | "tiff" | "bmp" | "svg"
        | "raw" | "cr2" | "nef" | "arw" | "dng" => Category::Pictures,
        "mp4" | "mkv" | "mov" | "webm" | "avi" | "m4v" | "wmv" | "flv" | "mpg" | "mpeg" => Category::Videos,
        "mp3" | "flac" | "ogg" | "opus" | "m4a" | "wav" | "aac" | "wma" | "aiff" => Category::Music,
        "zip" | "7z" | "tar" | "gz" | "xz" | "zst" | "bz2" | "rar" | "iso" | "img" | "deb" | "rpm" => {
            Category::Archives
        }
        _ => Category::Other,
    }
}

#[derive(Clone, Debug, Serialize, Deserialize)]
pub struct Summary {
    pub root: PathBuf,
    pub total: u64,
    /// (category name, bytes), largest first, empty ones left out.
    pub categories: Vec<(String, u64)>,
    pub largest: Vec<(PathBuf, u64)>,
    pub trash: u64,
    pub caches: u64,
    pub old_downloads: u64,
    #[serde(default)]
    pub skipped: u64,
    #[serde(default)]
    pub cache_location: Option<PathBuf>,
    /// Downloads not changed for 90 days, largest first (at most 500).
    pub old_download_items: Vec<(PathBuf, u64)>,
    #[serde(default)]
    pub old_download_candidates: Vec<OldDownload>,
    pub scanned_at: u64,
    /// Read back from the disk cache of an earlier daemon run: the page shows it and asks for a fresh scan.
    #[serde(default)]
    pub cached: bool,
}

#[derive(Clone, Debug, Deserialize, Serialize)]
pub struct OldDownload {
    path: PathBuf,
    bytes: u64,
    identity: FileIdentity,
}

#[derive(Clone, Debug, Deserialize, PartialEq, Eq, Serialize)]
struct FileIdentity {
    device: u64,
    inode: u64,
    size: u64,
    modified: (i64, i64),
    changed: (i64, i64),
}

impl FileIdentity {
    fn from(meta: &fs::Metadata) -> Self {
        Self {
            device: meta.dev(),
            inode: meta.ino(),
            size: meta.len(),
            modified: (meta.mtime(), meta.mtime_nsec()),
            changed: (meta.ctime(), meta.ctime_nsec()),
        }
    }
}

fn old_download(meta: &fs::Metadata, now: SystemTime) -> bool {
    meta.is_file() && meta.modified().is_ok_and(|m| now.duration_since(m).is_ok_and(|age| age > OLD_DOWNLOAD))
}

pub fn parse_old_download_candidates(json: &str) -> Option<Vec<OldDownload>> {
    let items: Vec<OldDownload> = serde_json::from_str(json).ok()?;
    (!items.is_empty() && items.len() <= MAX_OLD_ITEMS).then_some(items)
}

pub fn trash_old_downloads(items: &[OldDownload], ctl: &dyn Control) -> (Vec<UndoStep>, OpResult<CleanupReport>) {
    let home = home();
    let scope = CleanupScope::from_env(&home);
    let result = match scope.trash {
        Some(destination) => trash_old_downloads_rooted(&home, &destination, items, ctl),
        None => (Vec::new(), Err(OpError::Io(home.clone(), io::Error::other("Home Trash is outside the home scan")))),
    };
    invalidate(&home, &[home.as_path()]);
    result
}

fn trash_old_downloads_rooted(
    home: &Path,
    destination: &Path,
    items: &[OldDownload],
    ctl: &dyn Control,
) -> (Vec<UndoStep>, OpResult<CleanupReport>) {
    let home_fd = match openat(CWD, home, CLEAN_DIR, Mode::empty()) {
        Ok(fd) => fd,
        Err(e) => return (Vec::new(), Err(OpError::Io(home.to_path_buf(), e.into()))),
    };
    let open_trash = || -> io::Result<_> {
        let rel = scoped(home, destination).ok_or_else(|| io::Error::other("invalid Home Trash location"))?;
        let base = clean_open_or_create(&home_fd, rel)?;
        let files = clean_open_or_create(&base, Path::new("files"))?;
        let info = clean_open_or_create(&base, Path::new("info"))?;
        Ok((files, info))
    };
    let (files, info) = match open_trash() {
        Ok(dirs) => dirs,
        Err(e) => return (Vec::new(), Err(OpError::Io(destination.to_path_buf(), e))),
    };
    let trash = trash::ScopedTrash { path: destination, files: &files, info: &info };
    let downloads = home.join("Downloads");
    let mut seen = HashSet::new();
    let mut undo = Vec::new();
    let mut report = CleanupReport::default();
    let mut bytes: u64 = 0;
    for item in items {
        if ctl.cancelled() {
            return (undo, Err(OpError::Cancelled));
        }
        if !item.path.starts_with(&downloads)
            || item.path == downloads
            || scoped(home, &item.path).is_none()
            || !seen.insert(&item.path)
        {
            report.skipped += 1;
            continue;
        }
        let result = trash::trash_candidate(&item.path, &trash, || {
            let Ok(rel) = item.path.strip_prefix(home) else { return Ok(None) };
            let (Some(relative_parent), Some(name)) = (rel.parent(), rel.file_name()) else { return Ok(None) };
            let parent = clean_open(&home_fd, relative_parent)?;
            // O_PATH | O_NOFOLLOW obtains metadata for the name itself without
            // attempting to read it or following a symlink at the final component.
            let source = openat2(
                &parent,
                name,
                OFlags::PATH | OFlags::NOFOLLOW | OFlags::CLOEXEC,
                Mode::empty(),
                CLEAN_RESOLVE,
            )?;
            let meta = fs::File::from(source).metadata()?;
            Ok((!ctl.cancelled()
                && old_download(&meta, SystemTime::now())
                && FileIdentity::from(&meta) == item.identity)
                .then(|| (parent, name.to_os_string())))
        });
        if let Ok(Some(entry)) = result {
            undo.push(UndoStep::Trashed(entry));
            report.removed += 1;
            bytes = bytes.saturating_add(item.bytes);
        } else {
            report.skipped += 1;
        }
        ctl.progress(report.removed, bytes, &item.path);
    }
    if ctl.cancelled() { (undo, Err(OpError::Cancelled)) } else { (undo, Ok(report)) }
}

struct Cache {
    at: SystemTime,
    summary: Summary,
    /// Every folder under the root with the bytes under it.
    dirs: HashMap<PathBuf, u64>,
}

static CACHE: LazyLock<Mutex<HashMap<PathBuf, Cache>>> = LazyLock::new(|| Mutex::new(HashMap::new()));
// A scan already in flight when files change can finish, but cannot publish its stale view to the cache.
static CACHE_EPOCH: AtomicU64 = AtomicU64::new(0);

fn invalidate(home: &Path, changed: &[&Path]) {
    let touches = |root: &Path| changed.iter().any(|p| root.starts_with(*p) || p.starts_with(root));
    let mut cache = CACHE.lock().unwrap_or_else(PoisonError::into_inner);
    CACHE_EPOCH.fetch_add(1, Ordering::Relaxed);
    cache.retain(|root, _| {
        if touches(root) {
            let _ = fs::remove_file(saved_path(root));
            false
        } else {
            true
        }
    });
    // A previous process might have saved the Home scan without this process loading it.
    if touches(home) {
        let _ = fs::remove_file(saved_path(home));
    }
}

pub fn invalidate_trash(sources: &[PathBuf]) {
    let home = home();
    // The source and Home Trash can both change. Include Home as the Storage page's scan root.
    let changed: Vec<&Path> = sources.iter().map(PathBuf::as_path).chain(std::iter::once(home.as_path())).collect();
    invalidate(&home, &changed);
}

fn home() -> PathBuf {
    std::env::var_os("HOME").map_or_else(|| PathBuf::from("/"), PathBuf::from)
}

fn xdg_home(key: &str, default: PathBuf) -> PathBuf {
    std::env::var_os(key).map(PathBuf::from).filter(|p| p.is_absolute()).unwrap_or(default)
}

#[derive(Clone, Copy, Debug)]
pub enum CleanupKind {
    Caches,
    Trash,
}

impl CleanupKind {
    pub fn parse(kind: &str) -> Option<Self> {
        match kind {
            "caches" => Some(Self::Caches),
            "home-trash" => Some(Self::Trash),
            _ => None,
        }
    }
}

struct CleanupScope {
    caches: Option<PathBuf>,
    trash: Option<PathBuf>,
}

impl CleanupScope {
    fn new(home: &Path, cache: PathBuf, data: &Path) -> Self {
        let trash = data.join("Trash");
        let caches = (scoped(home, &cache).is_some() && !data.starts_with(&cache) && !cache.starts_with(&trash))
            .then_some(cache);
        let trash = scoped(home, &trash).is_some().then_some(trash);
        Self { caches, trash }
    }

    fn from_env(home: &Path) -> Self {
        Self::new(
            home,
            xdg_home("XDG_CACHE_HOME", home.join(".cache")),
            &xdg_home("XDG_DATA_HOME", home.join(".local/share")),
        )
    }
}

/// Only cleanup roots that the home scan covers. An XDG override elsewhere must not expand a destructive action.
fn scoped<'a>(home: &Path, path: &'a Path) -> Option<&'a Path> {
    let rel = path.strip_prefix(home).ok()?;
    (home.is_absolute()
        && home != Path::new("/")
        && !rel.as_os_str().is_empty()
        && rel.components().all(|c| matches!(c, Component::Normal(_))))
    .then_some(rel)
}

const CLEAN_DIR: OFlags = OFlags::RDONLY.union(OFlags::DIRECTORY).union(OFlags::CLOEXEC).union(OFlags::NOFOLLOW);
const CLEAN_RESOLVE: ResolveFlags = ResolveFlags::BENEATH.union(ResolveFlags::NO_SYMLINKS).union(ResolveFlags::NO_XDEV);

fn clean_open(dir: &OwnedFd, path: &Path) -> rustix::io::Result<OwnedFd> {
    openat2(dir, path, CLEAN_DIR, Mode::empty(), CLEAN_RESOLVE)
}

// Create only beneath the already opened directory. Re-open each newly
// created (or concurrently existing) component with the same scoped checks.
fn clean_open_or_create(dir: &OwnedFd, rel: &Path) -> io::Result<OwnedFd> {
    let mut current = dir.try_clone()?;
    for component in rel.components() {
        let Component::Normal(name) = component else {
            return Err(io::Error::other("invalid Home Trash component"));
        };
        let path = Path::new(name);
        current = match clean_open(&current, path) {
            Ok(next) => next,
            Err(Errno::NOENT) => {
                match mkdirat(&current, path, Mode::RWXU) {
                    Ok(()) | Err(Errno::EXIST) => {}
                    Err(e) => return Err(e.into()),
                }
                clean_open(&current, path)?
            }
            Err(e) => return Err(e.into()),
        };
    }
    Ok(current)
}

#[derive(Default, Serialize)]
pub struct CleanupReport {
    removed: u64,
    skipped: u64,
}

/// Enumerate before unlinking: don't remove entries from a directory while its iteration is still in progress.
fn clean_names(dir: &OwnedFd) -> rustix::io::Result<Vec<OsString>> {
    Dir::read_from(dir)?
        .filter_map(|entry| match entry {
            Ok(entry) if entry.file_name().to_bytes() == b"." || entry.file_name().to_bytes() == b".." => None,
            Ok(entry) => Some(Ok(OsStr::from_bytes(entry.file_name().to_bytes()).to_os_string())),
            Err(e) => Some(Err(e)),
        })
        .collect()
}

fn clean_entry(dir: &OwnedFd, name: &OsStr, depth: usize, ctl: &dyn Control, report: &mut CleanupReport) -> bool {
    if ctl.cancelled() {
        return false;
    }
    match statat(dir, name, AtFlags::SYMLINK_NOFOLLOW) {
        Ok(st) if FileType::from_raw_mode(st.st_mode) == FileType::Directory => {
            if depth == 256 {
                report.skipped += 1;
                return false;
            }
            let children = clean_open(dir, Path::new(name)).and_then(|child| {
                let names = clean_names(&child)?;
                let mut all = true;
                for name in names {
                    if !clean_entry(&child, &name, depth + 1, ctl, report) {
                        all = false;
                    }
                    if ctl.cancelled() {
                        break;
                    }
                }
                Ok(all)
            });
            match children {
                Ok(false) => return false, // Keep the directory and report the child that couldn't be cleaned.
                Err(Errno::NOENT) => return true,
                Err(_) => {
                    report.skipped += 1;
                    return false;
                }
                Ok(true) => {}
            }
            if ctl.cancelled() {
                return false;
            }
            match unlinkat(dir, name, AtFlags::REMOVEDIR) {
                Ok(()) => report.removed += 1,
                Err(Errno::NOENT) => {}
                Err(_) => {
                    report.skipped += 1;
                    return false;
                }
            }
            true
        }
        Ok(_) => match unlinkat(dir, name, AtFlags::empty()) {
            Ok(()) => {
                report.removed += 1;
                true
            }
            Err(Errno::NOENT) => true,
            Err(_) => {
                report.skipped += 1;
                false
            }
        },
        Err(Errno::NOENT) => true,
        Err(_) => {
            report.skipped += 1;
            false
        }
    }
}

/// An ordinary session job. No caller-supplied path, and no permission or mount boundary is bypassed.
pub fn cleanup(kind: CleanupKind, ctl: &dyn Control) -> OpResult<CleanupReport> {
    let home = home();
    cleanup_rooted(&home, &CleanupScope::from_env(&home), kind, ctl)
}

fn cleanup_rooted(home: &Path, scope: &CleanupScope, kind: CleanupKind, ctl: &dyn Control) -> OpResult<CleanupReport> {
    let base = match kind {
        CleanupKind::Caches => scope.caches.as_ref(),
        CleanupKind::Trash => scope.trash.as_ref(),
    }
    .ok_or_else(|| OpError::Io(home.to_path_buf(), io::Error::other("cleanup location is outside the home scan")))?;
    let result = cleanup_path(home, base, kind, ctl);
    // Some files may already have changed on cancellation or a partial result.
    invalidate(home, &[base]);
    result
}

fn cleanup_path(home: &Path, base: &Path, kind: CleanupKind, ctl: &dyn Control) -> OpResult<CleanupReport> {
    let rel = scoped(home, base)
        .ok_or_else(|| OpError::Io(base.to_path_buf(), io::Error::other("invalid cleanup location")))?;
    let map = |e: Errno| OpError::Io(base.to_path_buf(), e.into());
    let home_fd = openat(CWD, home, CLEAN_DIR, Mode::empty()).map_err(map)?;
    let mut report = CleanupReport::default();
    let base_fd = match clean_open(&home_fd, rel) {
        Ok(dir) => dir,
        Err(Errno::NOENT) => return Ok(report),
        Err(e) => return Err(map(e)),
    };
    let (files, info) = match kind {
        CleanupKind::Caches => (base_fd, None),
        CleanupKind::Trash => {
            let open = |component| match clean_open(&base_fd, Path::new(component)) {
                Ok(dir) => Ok(Some(dir)),
                Err(Errno::NOENT) => Ok(None),
                Err(e) => Err(map(e)),
            };
            let Some(files) = open("files")? else { return Ok(report) };
            (files, open("info")?)
        }
    };
    for name in clean_names(&files).map_err(map)? {
        if ctl.cancelled() {
            return Err(OpError::Cancelled);
        }
        if clean_entry(&files, &name, 0, ctl, &mut report)
            && let Some(ref info) = info
        {
            let mut sidecar = name;
            sidecar.push(".trashinfo");
            if let Err(e) = unlinkat(info, &sidecar, AtFlags::empty())
                && e != Errno::NOENT
            {
                report.skipped += 1;
            }
        }
        ctl.progress(report.removed, 0, base);
    }
    if ctl.cancelled() {
        return Err(OpError::Cancelled);
    }
    Ok(report)
}

/// Bytes on disk (blocks), so sparse files count what they use.
fn on_disk(meta: &fs::Metadata) -> u64 {
    meta.blocks().saturating_mul(512)
}

/// Walks `root` on one file system; hard links count once. `fresh`: walk even when a recent scan exists.
pub fn scan(root: &Path, fresh: bool, ctl: &dyn Control) -> OpResult<Summary> {
    if !fresh {
        let entries = CACHE.lock().unwrap_or_else(PoisonError::into_inner);
        if let Some(cache) = entries.get(root) {
            if cache.at.elapsed().is_ok_and(|age| age < CACHE_AGE) {
                return Ok(cache.summary.clone());
            }
        } else if let Some(saved) = load(root) {
            // After a restart the last scan answers at once; the page then asks for a fresh walk.
            return Ok(saved);
        }
    }
    let home = home();
    scan_rooted(root, &home, &CleanupScope::from_env(&home), ctl)
}

/// The walk behind `scan`, with the home folder that decides caches, app data, Trash and Downloads.
/// One walker's counts; the walkers' parts add up after the walk.
#[derive(Default)]
struct Part {
    /// Bytes of the files directly in each folder (every folder walked has an entry).
    direct: HashMap<PathBuf, u64>,
    per_category: HashMap<Category, u64>,
    old_items: Vec<OldDownload>,
    total: u64,
    trash: u64,
    caches: u64,
    files: u64,
    skipped: u64,
}

/// Folders waiting to be read, and how many walkers are reading one now.
struct Queue {
    todo: Vec<PathBuf>,
    busy: usize,
}

struct Walk<'a> {
    root: &'a Path,
    home: &'a Path,
    device: u64,
    now: SystemTime,
    downloads: PathBuf,
    trash_files: Option<PathBuf>,
    cache_dir: Option<&'a Path>,
    scan_cache: Option<PathBuf>,
    queue: Mutex<Queue>,
    wake: Condvar,
    stop: AtomicBool,
    files: AtomicU64,
    bytes: AtomicU64,
    /// Inodes with more than one link, so a hard link counts once.
    seen: Mutex<HashSet<(u64, u64)>>,
}

impl Walk<'_> {
    fn next(&self) -> Option<PathBuf> {
        let mut q = self.queue.lock().unwrap_or_else(PoisonError::into_inner);
        loop {
            if self.stop.load(Ordering::Relaxed) {
                return None;
            }
            if let Some(dir) = q.todo.pop() {
                q.busy += 1;
                return Some(dir);
            }
            if q.busy == 0 {
                return None;
            }
            q = self.wake.wait(q).unwrap_or_else(PoisonError::into_inner);
        }
    }

    fn done(&self, found: Vec<PathBuf>) {
        let mut q = self.queue.lock().unwrap_or_else(PoisonError::into_inner);
        q.busy -= 1;
        let last = q.busy == 0 && q.todo.is_empty() && found.is_empty();
        let more = found.len();
        q.todo.extend(found);
        drop(q);
        // New folders wake that many idle walkers; the last folder read wakes them all to finish.
        if last || more > 1 {
            self.wake.notify_all();
        } else if more == 1 {
            self.wake.notify_one();
        }
    }

    fn walker(&self) -> Part {
        let mut part = Part::default();
        let mut counted = 0u64;
        while let Some(dir) = self.next() {
            let mut found = Vec::new();
            let mut here = 0u64;
            if let Ok(entries) = fs::read_dir(&dir) {
                for entry in entries {
                    let Ok(entry) = entry else {
                        part.skipped += 1;
                        continue;
                    };
                    // DirEntry::metadata does not follow links (fstatat on the open folder).
                    let Ok(meta) = entry.metadata() else {
                        part.skipped += 1;
                        continue;
                    };
                    if meta.dev() != self.device {
                        continue;
                    }
                    if meta.is_dir() {
                        found.push(entry.path());
                        continue;
                    }
                    if meta.nlink() > 1
                        && !self.seen.lock().unwrap_or_else(PoisonError::into_inner).insert((meta.dev(), meta.ino()))
                    {
                        continue;
                    }
                    let bytes = on_disk(&meta);
                    let path = entry.path();
                    here += bytes;
                    part.files += 1;
                    let in_cache = self.cache_dir.is_some_and(|p| path.starts_with(p))
                        && self.scan_cache.as_ref().is_none_or(|p| !path.starts_with(p));
                    let in_trash = self.trash_files.as_ref().is_some_and(|p| path.starts_with(p));
                    let category = if in_cache { Category::Caches } else { category(&path, self.home) };
                    *part.per_category.entry(category).or_default() += bytes;
                    if in_trash {
                        part.trash += bytes;
                    } else if in_cache {
                        part.caches += bytes;
                    } else if path.starts_with(&self.downloads)
                        && path.to_str().is_some()
                        && old_download(&meta, self.now)
                    {
                        part.old_items.push(OldDownload { path, bytes, identity: FileIdentity::from(&meta) });
                    }
                }
            } else {
                part.skipped += 1;
            }
            part.total += here;
            self.files.fetch_add(part.files - counted, Ordering::Relaxed);
            counted = part.files;
            self.bytes.fetch_add(here, Ordering::Relaxed);
            part.direct.insert(dir, here);
            self.done(found);
        }
        part
    }
}

/// The walk behind `scan`, with the home folder that decides caches, app data, Trash and Downloads. Folders are read
/// by one walker per core; each folder's size is summed once from its files and subfolders after the walk.
fn scan_rooted(root: &Path, home: &Path, cleanup: &CleanupScope, ctl: &dyn Control) -> OpResult<Summary> {
    let epoch = CACHE_EPOCH.load(Ordering::Relaxed);
    let root_meta = fs::symlink_metadata(root).map_err(|e| OpError::Io(root.to_path_buf(), e))?;
    let walk = Walk {
        root,
        home,
        device: root_meta.dev(),
        now: SystemTime::now(),
        downloads: home.join("Downloads"),
        trash_files: cleanup.trash.as_ref().map(|p| p.join("files")),
        cache_dir: cleanup.caches.as_deref(),
        scan_cache: cleanup.caches.as_ref().map(|p| p.join(SCAN_CACHE_LOCATION)),
        queue: Mutex::new(Queue { todo: vec![root.to_path_buf()], busy: 0 }),
        wake: Condvar::new(),
        stop: AtomicBool::new(false),
        files: AtomicU64::new(0),
        bytes: AtomicU64::new(0),
        seen: Mutex::new(HashSet::new()),
    };
    let walkers = std::thread::available_parallelism().map_or(4, |n| n.get().clamp(2, 16));
    let parts: Vec<Part> = std::thread::scope(|scope| {
        let handles: Vec<_> = (0..walkers).map(|_| scope.spawn(|| walk.walker())).collect();
        // Control is not shared with the walkers: this thread reports progress and passes on a cancel.
        while handles.iter().any(|h| !h.is_finished()) {
            if ctl.cancelled() {
                walk.stop.store(true, Ordering::Relaxed);
                walk.wake.notify_all();
            }
            ctl.progress(walk.files.load(Ordering::Relaxed), walk.bytes.load(Ordering::Relaxed), walk.root);
            std::thread::sleep(PROGRESS_TICK);
        }
        handles.into_iter().filter_map(|h| h.join().ok()).collect()
    });
    if walk.stop.load(Ordering::Relaxed) {
        return Err(OpError::Cancelled);
    }

    let mut dirs: HashMap<PathBuf, u64> = HashMap::new();
    let mut per_category: HashMap<Category, u64> = HashMap::new();
    let mut old_items = Vec::new();
    let (mut total, mut trash_bytes, mut cache_bytes, mut files) = (0u64, 0u64, 0u64, 0u64);
    let mut skipped = 0;
    for part in parts {
        skipped += part.skipped;
        dirs.extend(part.direct);
        for (category, bytes) in part.per_category {
            *per_category.entry(category).or_default() += bytes;
        }
        old_items.extend(part.old_items);
        total += part.total;
        trash_bytes += part.trash;
        cache_bytes += part.caches;
        files += part.files;
    }
    // Deepest folders first, each adds its sum to its parent: every folder then holds all bytes under it.
    let mut order: Vec<PathBuf> = dirs.keys().filter(|p| p.as_path() != root).cloned().collect();
    order.sort_by_key(|p| std::cmp::Reverse(p.components().count()));
    for dir in order {
        let size = dirs.get(&dir).copied().unwrap_or(0);
        if let Some(parent) = dir.parent().and_then(|p| dirs.get_mut(p)) {
            *parent += size;
        }
    }

    let mut categories: Vec<(String, u64)> = Category::ALL
        .iter()
        .filter_map(|c| per_category.get(c).filter(|&&b| b > 0).map(|&b| (c.name().to_owned(), b)))
        .collect();
    categories.sort_by_key(|item| std::cmp::Reverse(item.1));
    old_items.sort_unstable_by(|a, b| b.bytes.cmp(&a.bytes).then_with(|| a.path.cmp(&b.path)));
    old_items.truncate(MAX_OLD_ITEMS);
    let summary = Summary {
        root: root.to_path_buf(),
        total,
        categories,
        largest: largest(root, &dirs),
        trash: if root == home { trash_bytes } else { 0 },
        caches: cache_bytes,
        old_downloads: old_items.iter().map(|item| item.bytes).sum(),
        skipped,
        cache_location: if root == home { cleanup.caches.clone() } else { None },
        old_download_items: old_items.iter().map(|item| (item.path.clone(), item.bytes)).collect(),
        old_download_candidates: old_items,
        scanned_at: walk.now.duration_since(UNIX_EPOCH).map_or(0, |d| d.as_secs()),
        cached: false,
    };
    ctl.progress(files, total, root);
    let mut cache = CACHE.lock().unwrap_or_else(PoisonError::into_inner);
    if CACHE_EPOCH.load(Ordering::Relaxed) == epoch {
        save(&summary);
        cache.insert(root.to_path_buf(), Cache { at: walk.now, summary: summary.clone(), dirs });
    }
    Ok(summary)
}

/// The last scan of `root` on disk (`$XDG_CACHE_HOME/andromeda/storage`), so the page shows numbers at once after a
/// restart while a fresh walk runs.
const SCAN_CACHE_LOCATION: &str = "andromeda/storage-v3";

fn saved_path(root: &Path) -> PathBuf {
    let base = xdg_home("XDG_CACHE_HOME", home().join(".cache"));
    let name: String =
        root.to_string_lossy().chars().map(|c| if c.is_ascii_alphanumeric() { c } else { '_' }).collect();
    base.join(SCAN_CACHE_LOCATION).join(format!("{name}.json"))
}

fn save(summary: &Summary) {
    let path = saved_path(&summary.root);
    let Ok(json) = serde_json::to_vec(summary) else { return };
    let tmp = path.with_extension("json.tmp");
    let written = path.parent().is_some_and(|dir| fs::create_dir_all(dir).is_ok())
        && fs::write(&tmp, json).is_ok()
        && fs::rename(&tmp, &path).is_ok();
    if !written {
        log::warn!("storage: cannot keep the scan of {} in {}", summary.root.display(), path.display());
    }
}

fn load(root: &Path) -> Option<Summary> {
    let mut summary: Summary = serde_json::from_slice(&fs::read(saved_path(root)).ok()?).ok()?;
    summary.cached = true;
    (summary.root == root).then_some(summary)
}

fn children<'a>(dir: &Path, dirs: &'a HashMap<PathBuf, u64>) -> Vec<(&'a PathBuf, u64)> {
    let mut out: Vec<_> = dirs.iter().filter(|(p, _)| p.parent() == Some(dir)).map(|(p, &s)| (p, s)).collect();
    out.sort_by(|a, b| b.1.cmp(&a.1).then_with(|| a.0.cmp(b.0)));
    out
}

/// One folder per top-level child: the child, or the subfolder that holds most of it.
fn largest(root: &Path, dirs: &HashMap<PathBuf, u64>) -> Vec<(PathBuf, u64)> {
    let mut by_parent: HashMap<&Path, Vec<(&PathBuf, u64)>> = HashMap::new();
    for (path, &size) in dirs {
        if let Some(parent) = path.parent() {
            by_parent.entry(parent).or_default().push((path, size));
        }
    }
    let mut out = Vec::new();
    for (child, size) in children(root, dirs) {
        let (mut at, mut at_size) = (child.clone(), size);
        while let Some((big, big_size)) =
            by_parent.get(at.as_path()).and_then(|kids| kids.iter().max_by_key(|k| k.1)).copied()
        {
            #[allow(clippy::cast_precision_loss)]
            if at_size == 0 || (big_size as f64) < DOMINANT * at_size as f64 {
                break;
            }
            (at, at_size) = (big.clone(), big_size);
        }
        if at_size > 0 {
            out.push((at, at_size));
        }
    }
    out.sort_by_key(|item| std::cmp::Reverse(item.1));
    out.truncate(LARGEST);
    out
}

/// Folders and files in `dir` with their bytes, largest first: folder sizes from the cached scan that covers `dir`.
pub fn folder(dir: &Path) -> std::io::Result<Vec<(PathBuf, u64, bool)>> {
    let cache = CACHE.lock().unwrap_or_else(PoisonError::into_inner);
    let dirs = cache
        .values()
        .find(|c| dir.starts_with(&c.summary.root))
        .map(|c| &c.dirs)
        .ok_or_else(|| std::io::Error::other("no storage scan covers this folder"))?;
    let mut out: Vec<(PathBuf, u64, bool)> =
        children(dir, dirs).into_iter().map(|(p, s)| (p.clone(), s, true)).collect();
    drop(cache);
    for entry in fs::read_dir(dir)?.flatten() {
        if let Ok(meta) = entry.metadata()
            && !meta.is_dir()
        {
            out.push((entry.path(), on_disk(&meta), false));
        }
    }
    out.sort_by_key(|item| std::cmp::Reverse(item.1));
    Ok(out)
}

#[cfg(test)]
#[allow(clippy::expect_used)]
mod tests {
    use super::*;
    use crate::ops::Resolution;

    struct Quietly;

    impl Control for Quietly {
        fn cancelled(&self) -> bool {
            false
        }
        fn progress(&self, _: u64, _: u64, _: &Path) {}
        fn conflict(&self, _: &Path, _: &Path) -> Option<(Resolution, bool)> {
            None
        }
    }

    fn bytes_of(summary: &Summary, name: &str) -> u64 {
        summary.categories.iter().find(|(n, _)| n == name).map_or(0, |(_, b)| *b)
    }

    #[test]
    fn totals_per_category_add_up_and_follow_kind_and_place() {
        let home = tempfile::tempdir().expect("tmp");
        let h = home.path();
        let write = |rel: &str, n: usize| {
            let p = h.join(rel);
            fs::create_dir_all(p.parent().expect("parent")).expect("mkdir");
            fs::write(&p, vec![7u8; n]).expect("write");
            on_disk(&fs::metadata(&p).expect("stat"))
        };
        let doc = write("Documents/report.pdf", 10_000) + write("notes.md", 5_000);
        let pic = write("Pictures/a.JPG", 20_000);
        let cache = write(".cache/thumbs/x.png", 30_000);
        let other = write("misc/blob.bin", 8_000);
        fs::hard_link(h.join("misc/blob.bin"), h.join("misc/blob-link.bin")).expect("hard link");
        let summary = scan_with_home(h, &Quietly);
        assert_eq!(bytes_of(&summary, "Documents"), doc);
        assert_eq!(bytes_of(&summary, "Pictures"), pic, "a .JPG is a picture");
        assert_eq!(bytes_of(&summary, "Caches"), cache, "a .png under ~/.cache is a cache, not a picture");
        assert_eq!(bytes_of(&summary, "Other"), other, "a hard link counts once");
        assert_eq!(summary.total, doc + pic + cache + other);
        assert_eq!(summary.caches, cache);
        assert_eq!(summary.categories.first().map(|(n, _)| n.as_str()), Some("Caches"), "largest first");
    }

    #[test]
    fn largest_folders_descend_into_a_dominant_subfolder() {
        let mut dirs = HashMap::new();
        let r = PathBuf::from("/h");
        for (p, s) in
            [("/h", 100), ("/h/.local", 70), ("/h/.local/share", 65), ("/h/.local/share/Steam", 60), ("/h/Videos", 30)]
        {
            dirs.insert(PathBuf::from(p), s);
        }
        let out = largest(&r, &dirs);
        assert_eq!(out, vec![(PathBuf::from("/h/.local/share/Steam"), 60), (PathBuf::from("/h/Videos"), 30)]);
    }

    fn scan_with_home(home: &Path, ctl: &dyn Control) -> Summary {
        let scope = CleanupScope::new(home, home.join(".cache"), &home.join(".local/share"));
        scan_rooted(home, home, &scope, ctl).expect("scan")
    }

    fn age_file(path: &Path) {
        let then = SystemTime::now() - Duration::from_secs(120 * 24 * 3600);
        fs::File::open(path)
            .expect("open fixture")
            .set_times(fs::FileTimes::new().set_modified(then))
            .expect("date fixture");
    }

    #[test]
    fn old_download_cleanup_skips_edited_replaced_and_linked_candidates() {
        let root = tempfile::tempdir().expect("private fixture");
        let home = root.path().join("home");
        let downloads = home.join("Downloads");
        let data = home.join(".local/share");
        let destination = data.join("Trash");
        let linked_parent = downloads.join("directory");
        let outside = root.path().join("outside");
        fs::create_dir_all(&linked_parent).unwrap();
        fs::create_dir(&outside).unwrap();
        let edited = downloads.join("edited");
        let replaced = downloads.join("replaced");
        let moved = downloads.join("unchanged");
        let linked = linked_parent.join("original");
        let fresh = downloads.join("fresh");
        for p in [&edited, &replaced, &moved, &linked, &fresh] {
            fs::write(p, b"before").unwrap();
            if p != &fresh {
                age_file(p);
            }
        }
        let scope = CleanupScope::new(&home, home.join(".cache"), &data);
        let scan = scan_rooted(&home, &home, &scope, &Quietly).unwrap();
        assert_eq!(scan.old_download_candidates.len(), 4);
        let expected =
            parse_old_download_candidates(&serde_json::to_string(&scan.old_download_candidates).unwrap()).unwrap();

        fs::write(&edited, b"edited").unwrap();
        fs::write(downloads.join("replacement"), b"same bytes").unwrap();
        fs::rename(downloads.join("replacement"), &replaced).unwrap();
        age_file(&replaced); // even a backdated replacement must not be eligible.
        fs::rename(&linked, outside.join("original")).unwrap();
        fs::remove_dir(&linked_parent).unwrap();
        std::os::unix::fs::symlink(&outside, &linked_parent).unwrap();

        let (undo, result) = trash_old_downloads_rooted(&home, &destination, &expected, &Quietly);
        let result = result.expect("scoped cleanup");
        assert_eq!((result.removed, result.skipped, undo.len()), (1, 3, 1));
        assert_eq!(fs::read(&edited).unwrap(), b"edited");
        assert_eq!(fs::read(&replaced).unwrap(), b"same bytes");
        assert_eq!(fs::read(outside.join("original")).unwrap(), b"before");
        assert!(fresh.is_file());
        assert!(!moved.exists());
        assert_eq!(fs::read(destination.join("files/unchanged")).unwrap(), b"before");
        assert_eq!(fs::read_dir(destination.join("info")).unwrap().count(), 1);
        let UndoStep::Trashed(entry) = &undo[0] else { panic!("expected trash undo") };
        assert_eq!(trash::restore(entry).unwrap(), moved);
    }

    #[test]
    fn old_downloads_refuse_linked_home_trash_and_metadata_directory() {
        let root = tempfile::tempdir().expect("private fixture");
        let home = root.path().join("home");
        let downloads = home.join("Downloads");
        let data = home.join(".local/share");
        let destination = data.join("Trash");
        let outside = root.path().join("outside");
        fs::create_dir_all(&downloads).unwrap();
        fs::create_dir_all(&data).unwrap();
        fs::create_dir(&outside).unwrap();
        let source = downloads.join("old");
        fs::write(&source, b"keep").unwrap();
        age_file(&source);
        let scope = CleanupScope::new(&home, home.join(".cache"), &data);
        let expected = scan_rooted(&home, &home, &scope, &Quietly).unwrap().old_download_candidates;
        assert_eq!(expected.len(), 1);

        std::os::unix::fs::symlink(&outside, &destination).unwrap();
        let (undo, result) = trash_old_downloads_rooted(&home, &destination, &expected, &Quietly);
        assert!(result.is_err() && undo.is_empty());
        assert!(source.exists());
        assert_eq!(fs::read_dir(&outside).unwrap().count(), 0);

        fs::remove_file(&destination).unwrap();
        fs::create_dir_all(destination.join("files")).unwrap();
        std::os::unix::fs::symlink(&outside, destination.join("info")).unwrap();
        let (undo, result) = trash_old_downloads_rooted(&home, &destination, &expected, &Quietly);
        assert!(result.is_err() && undo.is_empty());
        assert!(source.exists());
        assert_eq!(fs::read_dir(&outside).unwrap().count(), 0);
        assert_eq!(fs::read_dir(destination.join("files")).unwrap().count(), 0);
    }

    #[test]
    fn old_download_estimate_matches_the_actionable_batch() {
        let root = tempfile::tempdir().expect("private fixture");
        let home = root.path();
        let downloads = home.join("Downloads");
        fs::create_dir(&downloads).unwrap();
        for i in 0..=MAX_OLD_ITEMS {
            let p = downloads.join(format!("item-{i:04}"));
            fs::write(&p, vec![1u8; 8192]).unwrap();
            age_file(&p);
        }
        let scope = CleanupScope::new(home, home.join(".cache"), &home.join(".local/share"));
        let scan = scan_rooted(home, home, &scope, &Quietly).unwrap();
        assert_eq!(scan.old_download_candidates.len(), MAX_OLD_ITEMS);
        assert_eq!(scan.old_downloads, scan.old_download_candidates.iter().map(|item| item.bytes).sum::<u64>());
        assert_eq!(scan.old_download_items.len(), MAX_OLD_ITEMS);
        let all: u64 =
            fs::read_dir(&downloads).unwrap().map(|entry| on_disk(&entry.unwrap().metadata().unwrap())).sum();
        assert!(scan.old_downloads < all);
    }

    #[test]
    fn cleanup_respects_xdg_scope_and_leaves_external_trash() {
        let root = tempfile::tempdir().expect("tmp");
        let h = root.path().join("home");
        let cache = h.join("my-cache");
        let data = h.join("my-data");
        let fake_volume = root.path().join("other-volume");
        let home_trash = data.join("Trash");
        let write = |p: &Path| {
            fs::create_dir_all(p.parent().expect("parent")).expect("mkdir");
            fs::write(p, b"fixture").expect("write");
        };
        let default_cache = h.join(".cache/leave");
        let unrelated = h.join("Documents/leave");
        let external_trash = fake_volume.join(".Trash-1000/files/leave");
        write(&default_cache);
        write(&unrelated);
        write(&external_trash);
        write(&cache.join("app/item"));
        write(&home_trash.join("files/item"));
        write(&home_trash.join("info/item.trashinfo"));
        std::os::unix::fs::symlink(&unrelated, cache.join("link")).expect("symlink");

        let scope = CleanupScope::new(&h, cache.clone(), &data);
        let before = scan_rooted(&h, &h, &scope, &Quietly).expect("scan");
        assert!(before.caches > 0);
        assert!(before.trash > 0);
        assert_eq!(before.cache_location, Some(cache.clone()));
        let clean = cleanup_rooted(&h, &scope, CleanupKind::Caches, &Quietly).expect("clear");
        assert_eq!((clean.removed, clean.skipped), (3, 0));
        assert!(!CACHE.lock().unwrap_or_else(PoisonError::into_inner).contains_key(&h));
        assert!(load(&h).is_none(), "cleanup invalidates an earlier saved Home scan");
        let trash = cleanup_rooted(&h, &scope, CleanupKind::Trash, &Quietly).expect("trash");
        assert_eq!((trash.removed, trash.skipped), (1, 0));
        assert!(!home_trash.join("info/item.trashinfo").exists());
        assert!(cache.is_dir());
        assert!(default_cache.exists() && unrelated.exists() && external_trash.exists());
        let after = scan_rooted(&h, &h, &scope, &Quietly).expect("scan again");
        assert_eq!((after.caches, after.trash), (0, 0));

        let out = CleanupScope::new(&h, fake_volume.clone(), &data);
        assert!(cleanup_rooted(&h, &out, CleanupKind::Caches, &Quietly).is_err());
        assert!(external_trash.exists());
    }

    #[test]
    fn cancellation_after_the_first_removal_invalidates_the_saved_scan() {
        struct StopAfterRemoval(AtomicBool);
        impl Control for StopAfterRemoval {
            fn cancelled(&self) -> bool {
                self.0.load(Ordering::Relaxed)
            }
            fn progress(&self, files: u64, _: u64, _: &Path) {
                self.0.store(files != 0, Ordering::Relaxed);
            }
            fn conflict(&self, _: &Path, _: &Path) -> Option<(crate::ops::Resolution, bool)> {
                None
            }
        }
        let home = tempfile::tempdir().expect("tmp");
        let h = home.path();
        let cache = h.join(".cache");
        fs::create_dir(&cache).expect("mkdir");
        for name in ["one", "two"] {
            fs::write(cache.join(name), b"fixture").expect("write");
        }
        let scope = CleanupScope::new(h, cache.clone(), &h.join(".local/share"));
        let before = scan_rooted(h, h, &scope, &Quietly).expect("scan");
        save(&before); // deterministic even when an unrelated test invalidates during the walk
        assert!(load(h).is_some());
        let ctl = StopAfterRemoval(AtomicBool::new(false));
        assert!(matches!(cleanup_rooted(h, &scope, CleanupKind::Caches, &ctl), Err(OpError::Cancelled)));
        assert_eq!(fs::read_dir(&cache).expect("list").count(), 1);
        assert!(load(h).is_none(), "a later window must not reuse the pre-cleanup scan");
        assert!(!CACHE.lock().unwrap_or_else(PoisonError::into_inner).contains_key(h));
    }

    #[test]
    fn cleanup_reports_partial_permission_failure_without_retrying_as_admin() {
        use std::os::unix::fs::PermissionsExt as _;
        if rustix::process::geteuid().as_raw() == 0 {
            return; // Run as the desktop user; root can read the fixture by design.
        }
        let home = tempfile::tempdir().expect("tmp");
        let h = home.path();
        let cache = h.join(".cache");
        let blocked = cache.join("blocked");
        fs::create_dir_all(&blocked).expect("mkdir");
        fs::write(blocked.join("keep"), b"keep").expect("write");
        fs::set_permissions(&blocked, fs::Permissions::from_mode(0o000)).expect("deny");
        fs::write(cache.join("remove"), b"remove").expect("write");
        let scope = CleanupScope::new(h, cache.clone(), &h.join(".local/share"));
        let before = scan_rooted(h, h, &scope, &Quietly);
        let cleaned = cleanup_rooted(h, &scope, CleanupKind::Caches, &Quietly);
        fs::set_permissions(&blocked, fs::Permissions::from_mode(0o700)).expect("restore fixture permissions");
        assert_eq!(before.expect("scan").skipped, 1);
        let cleaned = cleaned.expect("clear");
        assert_eq!((cleaned.removed, cleaned.skipped), (1, 1));
        assert!(blocked.join("keep").is_file());
        assert!(!cache.join("remove").exists());
    }
}
