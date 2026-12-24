//! The two forms of a setup, an uncompressed tar and a folder of plain files. The reader treats both as hostile.

use crate::apps::Apps;
use crate::disk::Disk;
use crate::gather::{hex, sha256};
use crate::scopes::Scopes;
use crate::steps::System;
use crate::{FORMAT, Fail, Part, own, picture};
use anyhow::{Context, Result};
use rustix::fs::{AtFlags, FileType, Mode, OFlags, RenameFlags};
use rustix::io::Errno;
use rustix::process::{Resource, Rlimit, getrlimit, setrlimit};
use sha2::{Digest, Sha256};
use std::borrow::Cow;
use std::collections::{BTreeMap, BTreeSet};
use std::ffi::{OsStr, OsString};
use std::fs::File;
use std::io::{self, BufWriter, Read, Write};
use std::os::fd::OwnedFd;
use std::os::unix::ffi::OsStrExt;
use std::path::{Path, PathBuf};
use toml::value::Datetime;
use toml::{Table, Value};

pub const MAX_NAME: usize = 240;
pub const MAX_ENTRIES: usize = 5000;
pub const MAX_BYTES: u64 = 600 << 20;
pub const MAX_DOCUMENT: u64 = 4 << 20;
pub const MAX_DEPTH: usize = 32;
/// What one packed file, and all of them, may hold; below the reader's limit so that it takes what we write.
pub const MAX_CARRIED_FILE: u64 = 50 << 20;
pub const MAX_CARRIED: u64 = 500 << 20;
pub const EXTENSION: &str = "andromeda-setup";

pub const SETUP: &str = "setup.toml";
pub const LOCK: &str = "setup.lock";
const TEMPORARY: &str = ".andromeda-setup.tmp";
/// Stands in `folder_state` for what is no plain file.
const NOT_A_FILE: &str = "?";

/// Settings per owner: `compositor`, `shell`, `app.<name>`.
pub type Trees = BTreeMap<String, Table>;

#[derive(Debug, Clone, Default, PartialEq)]
pub struct Head {
    pub name: String,
    pub created: Option<Datetime>,
    pub andromeda: String,
    pub parts: BTreeSet<Part>,
    pub version: BTreeMap<String, i64>,
    /// Role to connector name on the computer the setup comes from.
    pub screens: BTreeMap<String, String>,
    /// The entries of your own files, as paths below home.
    pub own: Vec<String>,
}

#[derive(Debug, Clone)]
pub enum Data {
    Bytes(Vec<u8>),
    Path(PathBuf),
    /// Read side: only the checksum is kept.
    Unread,
}

#[derive(Debug, Clone)]
pub struct Blob {
    pub sha256: String,
    pub size: u64,
    pub data: Data,
    /// The owner may run it: of your own files only.
    pub exec: bool,
}

#[derive(Debug, Clone, Default)]
pub struct Setup {
    pub head: Head,
    /// What the user chose.
    pub trees: Trees,
    /// Every effective value.
    pub lock: Trees,
    /// `images/…` and `files/…`.
    pub files: BTreeMap<String, Blob>,
    pub apps: Apps,
    /// The `[system]` table: a language and a time zone as text, which may be unknown here.
    pub system: Table,
    /// Read side: the names of a folder that no longer match its lock, sorted.
    pub edited: Vec<String>,
    /// Read side, of a folder: the checksum of each name as its bytes were read, empty for one its lock lists and the
    /// folder lacks.
    pub read: BTreeMap<String, String>,
}

/// Looks for the marks of an unfinished merge at line starts, fed piece by piece.
#[derive(Default)]
struct Marks {
    line: [u8; 9],
    length: usize,
    found: bool,
}

impl Marks {
    fn push(&mut self, chunk: &[u8], separator: bool) {
        for &byte in chunk {
            if byte == b'\n' {
                self.end(separator);
            } else {
                if let Some(slot) = self.line.get_mut(self.length) {
                    *slot = byte;
                }
                self.length += 1;
            }
        }
    }

    fn end(&mut self, separator: bool) {
        let start = &self.line[..self.length.min(self.line.len())];
        let between = start == b"=======" || start == b"=======\r";
        self.found |= start.starts_with(b"<<<<<<< ") || start.starts_with(b">>>>>>> ") || (separator && between);
        self.length = 0;
    }
}

/// Whether `text` holds merge marks. `separator`: a line of `=======` alone is one too, as in TOML and JSON, where it
/// can be nothing else; in other text it may underline a heading.
pub fn has_merge_marks(text: &str, separator: bool) -> bool {
    let mut marks = Marks::default();
    marks.push(text.as_bytes(), separator);
    marks.end(separator);
    marks.found
}

/// Whether a line of `=======` alone is a merge mark in the file of this name.
pub fn is_structured(name: &str) -> bool {
    let extension = Path::new(name).extension().and_then(OsStr::to_str).unwrap_or_default();
    ["toml", "json", "lock"].iter().any(|known| extension.eq_ignore_ascii_case(known))
}

pub(crate) enum Found {
    File(File, u64),
    Dir(OwnedFd),
    Link,
    Special,
}

/// Opens a folder, following a link to it.
pub(crate) fn open_dir(path: &Path) -> rustix::io::Result<OwnedFd> {
    rustix::fs::open(path, OFlags::RDONLY | OFlags::DIRECTORY | OFlags::CLOEXEC, Mode::empty())
}

/// Opens one name in a folder without following a link; `None` when there is nothing there.
pub(crate) fn open_at(dir: &OwnedFd, name: &OsStr) -> rustix::io::Result<Option<Found>> {
    let flags = OFlags::RDONLY | OFlags::NOFOLLOW | OFlags::NONBLOCK | OFlags::CLOEXEC;
    let fd = match rustix::fs::openat(dir, name, flags, Mode::empty()) {
        Ok(fd) => fd,
        Err(Errno::NOENT) => return Ok(None),
        Err(Errno::LOOP) => return Ok(Some(Found::Link)),
        Err(Errno::NXIO) => return Ok(Some(Found::Special)),
        Err(e) => return Err(e),
    };
    let stat = rustix::fs::fstat(&fd)?;
    Ok(Some(match FileType::from_raw_mode(stat.st_mode) {
        FileType::RegularFile => Found::File(File::from(fd), u64::try_from(stat.st_size).unwrap_or(0)),
        FileType::Directory => Found::Dir(fd),
        _ => Found::Special,
    }))
}

pub(crate) fn sorted(dir: &OwnedFd) -> rustix::io::Result<Vec<OsString>> {
    let mut names = Vec::new();
    for entry in rustix::fs::Dir::read_from(dir)? {
        let entry = entry?;
        let name = entry.file_name().to_bytes();
        if name != b"." && name != b".." {
            names.push(OsStr::from_bytes(name).to_owned());
        }
    }
    names.sort();
    Ok(names)
}

fn refuse(code: &'static str, message: impl Into<String>) -> anyhow::Error {
    Fail::new(code, message, "Export the setup again.").into()
}

fn damaged() -> anyhow::Error {
    refuse("damaged", "The file is damaged or is not a setup file.")
}

fn truncated() -> anyhow::Error {
    refuse("truncated", "The file is cut off before its end.")
}

fn is_hex(c: u8) -> bool {
    c.is_ascii_digit() || (b'a'..=b'f').contains(&c)
}

fn check_name(name: &str) -> Result<()> {
    let plain = |s: &str| !s.is_empty() && s != "." && s != "..";
    let allowed = name.len() <= MAX_NAME
        && !name.contains(char::is_control)
        && name.split('/').all(plain)
        && match name.split_once('/') {
            None => name == SETUP || name == LOCK,
            Some(("images", image)) => image.split_once('.').is_some_and(|(hash, extension)| {
                hash.len() == 16
                    && hash.bytes().all(is_hex)
                    && !extension.is_empty()
                    && extension.bytes().all(|b| b.is_ascii_lowercase())
            }),
            // Dot-names are allowed only below home.
            Some(("files", rest)) => match rest.split_once('/') {
                Some(("home", _)) => true,
                Some(("config" | "data" | "state", _)) => !rest.split('/').any(|segment| segment.starts_with('.')),
                _ => false,
            },
            Some(_) => false,
        };
    if allowed { Ok(()) } else { Err(bad_name(name)) }
}

fn bad_name(name: &str) -> anyhow::Error {
    let shown: String = name.chars().take(80).collect();
    refuse("bad-name", format!("The setup holds a file name that is not allowed: {shown:?}"))
}

fn depth(value: &Value) -> usize {
    match value {
        Value::Table(table) => 1 + table.values().map(depth).max().unwrap_or(0),
        Value::Array(array) => array.iter().map(depth).max().unwrap_or(0),
        _ => 0,
    }
}

/// Levels of tables below the owner's own table.
fn deepest(table: &Table) -> usize {
    table.values().map(depth).max().unwrap_or(0)
}

fn too_deep(name: &str) -> anyhow::Error {
    refuse("too-deep", format!("{name} nests its tables too deeply."))
}

fn parse_document(bytes: &[u8], name: &str) -> Result<Table> {
    let bad = || refuse("bad-toml", format!("{name} cannot be read."));
    let text = std::str::from_utf8(bytes).map_err(|_| bad())?;
    if has_merge_marks(text, true) {
        return Err(merge_marks(name));
    }
    let table: Table = toml::from_str(text).map_err(|_| bad())?;
    // `[app.<name>]` adds two levels above an owner's tables.
    if deepest(&table) > MAX_DEPTH + 2 {
        return Err(too_deep(name));
    }
    Ok(table)
}

pub(crate) fn merge_marks(name: &str) -> anyhow::Error {
    let message = format!("{name} holds unresolved merge marks.");
    Fail::new("merge-marks", message, "Finish the merge, then try again.").into()
}

fn sort(value: &Value) -> Value {
    match value {
        Value::Table(table) => Value::Table(sort_table(table)),
        Value::Array(array) => Value::Array(array.iter().map(sort).collect()),
        other => other.clone(),
    }
}

fn sort_table(table: &Table) -> Table {
    let mut keys: Vec<&String> = table.keys().collect();
    keys.sort();
    keys.into_iter().filter_map(|key| Some((key.clone(), sort(table.get(key)?)))).collect()
}

fn trees_table(trees: &Trees) -> Table {
    let mut out = Table::new();
    let mut apps = Table::new();
    for (owner, tree) in trees.iter().filter(|(_, tree)| !tree.is_empty()) {
        match owner.strip_prefix("app.") {
            Some(app) => apps.insert(app.to_owned(), Value::Table(sort_table(tree))),
            None => out.insert(owner.clone(), Value::Table(sort_table(tree))),
        };
    }
    if !apps.is_empty() {
        out.insert("app".to_owned(), Value::Table(apps));
    }
    out
}

fn strings<'a>(entries: impl IntoIterator<Item = (&'a String, &'a String)>) -> Table {
    entries.into_iter().map(|(k, v)| (k.clone(), Value::String(v.clone()))).collect()
}

fn section(name: &str, table: Table) -> Table {
    Table::from_iter([(name.to_owned(), Value::Table(table))])
}

fn join(first: &Table, second: &Table) -> Result<Vec<u8>> {
    let mut text = toml::to_string(first)?;
    if !second.is_empty() {
        if !text.is_empty() {
            text.push('\n');
        }
        text.push_str(&toml::to_string(second)?);
    }
    Ok(text.into_bytes())
}

fn setup_toml(setup: &Setup) -> Result<Vec<u8>> {
    let head = &setup.head;
    let parts = head.parts.iter().map(|part| Value::String(part.name().to_owned())).collect();
    let version: Table = head.version.iter().map(|(k, v)| (k.clone(), Value::Integer(*v))).collect();
    let mut table = Table::new();
    table.insert("format".to_owned(), Value::Integer(FORMAT));
    table.insert("name".to_owned(), Value::String(head.name.clone()));
    if let Some(created) = head.created {
        table.insert("created".to_owned(), Value::Datetime(created));
    }
    table.insert("andromeda".to_owned(), Value::String(head.andromeda.clone()));
    table.insert("parts".to_owned(), Value::Array(parts));
    table.insert("version".to_owned(), Value::Table(version));
    if !head.screens.is_empty() {
        table.insert("screens".to_owned(), Value::Table(strings(&head.screens)));
    }
    if !head.own.is_empty() {
        table.insert("own".to_owned(), array(&head.own));
    }
    let mut rest = trees_table(&setup.trees);
    for (name, table) in [("apps", setup.apps.to_table()), ("system", setup.system.clone())] {
        if !table.is_empty() {
            rest.insert(name.to_owned(), Value::Table(table));
        }
    }
    join(&section("setup", table), &rest)
}

fn array(names: &[String]) -> Value {
    Value::Array(names.iter().cloned().map(Value::String).collect())
}

/// `exec` comes first: a key without a table stands before every table.
fn lock_toml(lock: &Trees, files: &BTreeMap<String, String>, exec: &[String]) -> Result<Vec<u8>> {
    let mut out = Vec::new();
    if !exec.is_empty() {
        out = toml::to_string(&Table::from_iter([("exec".to_owned(), array(exec))]))?.into_bytes();
        out.push(b'\n');
    }
    out.extend(join(&trees_table(lock), &section("files", strings(files)))?);
    Ok(out)
}

struct Documents {
    setup: Vec<u8>,
    lock: Vec<u8>,
    checksums: BTreeMap<String, String>,
    exec: Vec<String>,
}

/// The two documents, after the checks the reader would refuse them for.
fn documents(setup: &Setup) -> Result<Documents> {
    let text = setup_toml(setup)?;
    let mut checksums: BTreeMap<String, String> =
        setup.files.iter().map(|(name, blob)| (name.clone(), blob.sha256.clone())).collect();
    checksums.insert(SETUP.to_owned(), sha256(&text));
    let exec: Vec<String> = setup.files.iter().filter(|(_, blob)| blob.exec).map(|(name, _)| name.clone()).collect();
    let lock = lock_toml(&setup.lock, &checksums, &exec)?;
    for name in checksums.keys() {
        check_name(name)?;
    }
    if setup.trees.values().chain(setup.lock.values()).any(|tree| deepest(tree) > MAX_DEPTH) {
        return Err(too_deep("This setup"));
    }
    let total: u64 = setup.files.values().map(|blob| blob.size).sum::<u64>() + (text.len() + lock.len()) as u64;
    if text.len() as u64 > MAX_DOCUMENT || lock.len() as u64 > MAX_DOCUMENT || total > MAX_BYTES {
        return Err(refuse("too-large", "This setup is too large to be written."));
    }
    if setup.files.len() + 2 > MAX_ENTRIES {
        return Err(refuse("too-many", "This setup holds too many files."));
    }
    Ok(Documents { setup: text, lock, checksums, exec })
}

fn content<'a>(name: &str, blob: &'a Blob) -> Result<Cow<'a, [u8]>> {
    let bytes: Cow<'a, [u8]> = match &blob.data {
        Data::Bytes(bytes) => Cow::Borrowed(bytes),
        // Only pictures are read by path; they are cleaned again as they were for their checksum.
        Data::Path(path) => {
            let mut bytes = Vec::new();
            File::open(path)
                .and_then(|file| file.take(MAX_CARRIED_FILE + 1).read_to_end(&mut bytes))
                .with_context(|| format!("{} cannot be read", path.display()))?;
            let extension = path.extension().and_then(OsStr::to_str).unwrap_or_default().to_ascii_lowercase();
            Cow::Owned(picture::clean(&extension, &bytes).map_err(|_| changed(name))?.into_owned())
        }
        Data::Unread => anyhow::bail!("{name} was not read"),
    };
    if sha256(&bytes) != blob.sha256 {
        return Err(changed(name));
    }
    Ok(bytes)
}

fn changed(name: &str) -> anyhow::Error {
    Fail::new("changed", format!("{name} changed while it was read."), "Try again.").into()
}

fn append(builder: &mut tar::Builder<impl Write>, name: &str, bytes: &[u8]) -> io::Result<()> {
    let mut header = tar::Header::new_gnu();
    header.set_entry_type(tar::EntryType::Regular);
    header.set_size(bytes.len() as u64);
    header.set_mode(0o644);
    header.set_mtime(0);
    header.set_uid(0);
    header.set_gid(0);
    builder.append_data(&mut header, name, bytes)
}

fn exists(path: &Path) -> anyhow::Error {
    Fail::new("exists", format!("{} already exists.", path.display()), "Add --force to replace it.").into()
}

fn write_archive<W: Write>(setup: &Setup, documents: &Documents, out: W) -> Result<W> {
    let mut builder = tar::Builder::new(out);
    append(&mut builder, SETUP, &documents.setup)?;
    append(&mut builder, LOCK, &documents.lock)?;
    for (name, blob) in &setup.files {
        append(&mut builder, name, &content(name, blob)?)?;
    }
    Ok(builder.into_inner()?)
}

/// Counts what is written to it.
struct Counter(u64);

impl Write for Counter {
    fn write(&mut self, bytes: &[u8]) -> io::Result<usize> {
        self.0 += bytes.len() as u64;
        Ok(bytes.len())
    }

    fn flush(&mut self) -> io::Result<()> {
        Ok(())
    }
}

/// The size `write_tar` would give.
pub fn tar_size(setup: &Setup) -> Result<u64> {
    Ok(write_archive(setup, &documents(setup)?, Counter(0))?.0)
}

/// What `write_folder` would give; nothing is written.
pub fn folder_preview(setup: &Setup, target: &Path) -> Result<Written> {
    let documents = documents(setup)?;
    let mut bytes = (documents.setup.len() + documents.lock.len()) as u64;
    for (name, blob) in &setup.files {
        bytes += content(name, blob)?.len() as u64;
    }
    let disk = Disk::default();
    let edited = if target.is_dir() {
        let folder = Dest::open(&disk, target)?;
        folder.edited_since(&folder.written_before()?, &documents.checksums)?
    } else {
        Vec::new()
    };
    Ok(Written { bytes, edited })
}

/// Writes beside the target, syncs and renames. Returns the size.
pub fn write_tar(setup: &Setup, target: &Path, force: bool) -> Result<u64> {
    let documents = documents(setup)?;
    if target.is_dir() || (!force && target.symlink_metadata().is_ok()) {
        return Err(exists(target));
    }
    let parent = target.parent().filter(|p| !p.as_os_str().is_empty()).unwrap_or(Path::new("."));
    let name = target.file_name().ok_or_else(|| Fail::usage("The target is not a file name."))?;
    let mut temporary = OsString::from(".");
    temporary.push(name);
    temporary.push(format!(".{}.tmp", std::process::id()));
    let temporary = parent.join(temporary);
    let file = File::options()
        .write(true)
        .create_new(true)
        .open(&temporary)
        .with_context(|| format!("cannot write in {}", parent.display()))?;
    let written = write_archive(setup, &documents, BufWriter::new(file))
        .and_then(|out| out.into_inner().map_err(io::IntoInnerError::into_error)?.sync_all().map_err(Into::into));
    let done = written.and_then(|()| {
        let flags = if force { RenameFlags::empty() } else { RenameFlags::NOREPLACE };
        let cwd = rustix::fs::CWD;
        match rustix::fs::renameat_with(cwd, &temporary, cwd, target, flags) {
            Ok(()) => Ok(()),
            Err(Errno::EXIST) => Err(exists(target)),
            // Filesystems without RENAME_NOREPLACE: the target was absent above.
            Err(Errno::INVAL) => std::fs::rename(&temporary, target).map_err(Into::into),
            Err(e) => Err(anyhow::Error::from(e).context(format!("cannot write {}", target.display()))),
        }
    });
    if done.is_err() {
        drop(std::fs::remove_file(&temporary));
    }
    done?;
    File::open(parent)?.sync_all()?;
    Ok(target.metadata()?.len())
}

fn conflict(name: &str) -> anyhow::Error {
    let message = format!("The folder already has its own {name}; it is left as it is.");
    Fail::new("folder-conflict", message, "Move that file away, or choose another folder.").into()
}

/// The setup folder that is written or looked at, every operation behind the disk's hook.
struct Dest<'a> {
    disk: &'a Disk,
    path: &'a Path,
    root: OwnedFd,
}

impl<'a> Dest<'a> {
    fn open(disk: &'a Disk, path: &'a Path) -> Result<Dest<'a>> {
        disk.step("open", path)?;
        let root = open_dir(path).with_context(|| format!("cannot open {}", path.display()))?;
        Ok(Dest { disk, path, root })
    }

    /// `None` when there is no folder at `path`.
    fn find(disk: &'a Disk, path: &'a Path) -> Result<Option<Dest<'a>>> {
        disk.step("open", path)?;
        match open_dir(path) {
            Ok(root) => Ok(Some(Dest { disk, path, root })),
            Err(Errno::NOENT | Errno::NOTDIR) => Ok(None),
            Err(e) => Err(anyhow::Error::from(e).context(format!("cannot open {}", path.display()))),
        }
    }

    fn step(&self, what: &str, name: &str) -> Result<()> {
        Ok(self.disk.step(what, &self.path.join(name))?)
    }

    /// The folder that holds `name`, never through a link. `None` when it is absent and `create` is off.
    fn parent_of<'n>(&self, name: &'n str, create: bool) -> Result<Option<(OwnedFd, &'n str)>> {
        let mut dir = self.root.try_clone()?;
        let mut segments: Vec<&str> = name.split('/').collect();
        let leaf = segments.pop().unwrap_or(name);
        for segment in segments {
            if create {
                self.step("mkdir", name)?;
                match rustix::fs::mkdirat(&dir, segment, Mode::from_raw_mode(0o755)) {
                    Ok(()) | Err(Errno::EXIST) => {}
                    Err(e) => return Err(anyhow::Error::from(e).context(format!("cannot create {segment}"))),
                }
            }
            dir = match open_at(&dir, OsStr::new(segment))? {
                Some(Found::Dir(inner)) => inner,
                None => return Ok(None),
                Some(_) => return Err(conflict(segment)),
            };
        }
        Ok(Some((dir, leaf)))
    }

    /// Replaces one file in the folder through a temporary file at its top, which readers ignore.
    fn replace(&self, name: &str, bytes: &[u8]) -> Result<()> {
        let (parent, leaf) = self.parent_of(name, true)?.ok_or_else(|| conflict(name))?;
        self.step("unlink", TEMPORARY)?;
        match rustix::fs::unlinkat(&self.root, TEMPORARY, AtFlags::empty()) {
            Ok(()) | Err(Errno::NOENT) => {}
            Err(e) => return Err(e.into()),
        }
        let flags = OFlags::WRONLY | OFlags::CREATE | OFlags::EXCL | OFlags::CLOEXEC;
        self.step("create", TEMPORARY)?;
        let mut file = File::from(rustix::fs::openat(&self.root, TEMPORARY, flags, Mode::from_raw_mode(0o644))?);
        let done = self.step("write", name).and_then(|()| Ok(file.write_all(bytes)?));
        let done = done.and_then(|()| self.step("fsync", name)).and_then(|()| Ok(file.sync_all()?));
        let done = done.and_then(|()| self.step("rename", name));
        let done = done.and_then(|()| Ok(rustix::fs::renameat(&self.root, TEMPORARY, &parent, leaf)?));
        if done.is_err() {
            // The write's own error is the one to report.
            let _ = rustix::fs::unlinkat(&self.root, TEMPORARY, AtFlags::empty());
        }
        done.with_context(|| format!("cannot write {name}"))?;
        self.step("fsync folder", name)?;
        rustix::fs::fsync(&parent)?;
        Ok(())
    }

    /// Removes a file and the folders it leaves empty; nothing there is fine.
    fn remove(&self, name: &str) -> Result<()> {
        let Some((parent, leaf)) = self.parent_of(name, false)? else { return Ok(()) };
        self.step("unlink", name)?;
        match rustix::fs::unlinkat(&parent, leaf, AtFlags::empty()) {
            Ok(()) | Err(Errno::NOENT) => {}
            Err(e) => return Err(anyhow::Error::from(e).context(format!("cannot remove {name}"))),
        }
        let mut folder = name;
        while let Some((above, _)) = folder.rsplit_once('/') {
            folder = above;
            let Some((parent, leaf)) = self.parent_of(folder, false)? else { break };
            self.step("rmdir", folder)?;
            if rustix::fs::unlinkat(&parent, leaf, AtFlags::REMOVEDIR).is_err() {
                break;
            }
        }
        Ok(())
    }

    /// The bytes of the document `name`; `None` when there is none.
    fn document(&self, name: &str) -> Result<Option<Vec<u8>>> {
        self.step("read", name)?;
        let file = match open_at(&self.root, OsStr::new(name))? {
            None => return Ok(None),
            Some(Found::File(file, size)) if size <= MAX_DOCUMENT => file,
            Some(_) => return Err(conflict(name)),
        };
        let mut bytes = Vec::new();
        file.take(MAX_DOCUMENT).read_to_end(&mut bytes)?;
        Ok(Some(bytes))
    }

    /// The names our last export into this folder wrote, each with its checksum then.
    fn written_before(&self) -> Result<BTreeMap<String, String>> {
        let Some(bytes) = self.document(LOCK)? else { return Ok(BTreeMap::new()) };
        let lock = parse_document(&bytes, LOCK)?;
        let entries = lock.get("files").and_then(Value::as_table).into_iter().flatten();
        Ok(entries
            .filter(|(name, _)| check_name(name).is_ok() && *name != LOCK)
            .map(|(name, checksum)| (name.clone(), checksum.as_str().unwrap_or_default().to_owned()))
            .collect())
    }

    /// The checksum of what stands at `name`: empty for nothing, `NOT_A_FILE` for anything else.
    fn checksum(&self, name: &str) -> Result<String> {
        self.step("read", name)?;
        let Ok(found) = self.parent_of(name, false) else { return Ok(NOT_A_FILE.to_owned()) };
        let Some((parent, leaf)) = found else { return Ok(String::new()) };
        Ok(match open_at(&parent, OsStr::new(leaf))? {
            None => String::new(),
            Some(Found::File(file, size)) if size <= MAX_CARRIED_FILE => {
                let mut hash = Sha256::new();
                io::copy(&mut file.take(size), &mut hash)?;
                hex(&hash.finalize())
            }
            Some(_) => NOT_A_FILE.to_owned(),
        })
    }

    /// The names that hold neither what the last export wrote nor what this one writes, sorted.
    fn edited_since(&self, old: &BTreeMap<String, String>, new: &BTreeMap<String, String>) -> Result<Vec<String>> {
        let mut edited = Vec::new();
        for (name, before) in old.iter().filter(|(_, before)| !before.is_empty()) {
            let now = self.checksum(name)?;
            let lost = now != *before
                && match new.get(name) {
                    Some(after) => now != *after,
                    None => !now.is_empty(),
                };
            if lost {
                edited.push(name.clone());
            }
        }
        Ok(edited)
    }
}

/// Every name a setup has in a folder, with the checksum of what is written there.
pub fn checksums(setup: &Setup) -> Result<BTreeMap<String, String>> {
    let documents = documents(setup)?;
    let mut checksums = documents.checksums;
    checksums.insert(LOCK.to_owned(), sha256(&documents.lock));
    Ok(checksums)
}

/// What stands in the folder at each of `names`: its checksum, empty for nothing, `?` for what is no plain file.
pub fn folder_state<'n>(
    disk: &Disk,
    target: &Path,
    names: impl IntoIterator<Item = &'n String>,
) -> Result<BTreeMap<String, String>> {
    let folder = Dest::find(disk, target)?;
    let state = |name: &String| {
        Ok((name.clone(), folder.as_ref().map_or_else(|| Ok(String::new()), |folder| folder.checksum(name))?))
    };
    names.into_iter().map(state).collect()
}

/// The names the folder's lock lists, and whether the export that wrote it did not finish.
pub fn folder_lock(disk: &Disk, target: &Path) -> Result<Option<(Vec<String>, bool)>> {
    let Some(folder) = Dest::find(disk, target)? else { return Ok(None) };
    let old = folder.written_before()?;
    let unfinished = old.values().any(String::is_empty);
    Ok((!old.is_empty()).then(|| (old.into_keys().collect(), unfinished)))
}

/// Whether the folder holds a setup of an export, finished or not.
pub fn holds_setup(disk: &Disk, target: &Path) -> Result<bool> {
    let Some(folder) = Dest::find(disk, target)? else { return Ok(false) };
    disk.step("list", target)?;
    let setup = sorted(&folder.root)?.iter().any(|name| name == SETUP);
    Ok(setup || folder.written_before().is_ok_and(|old| old.values().any(String::is_empty)))
}

/// The `[setup]` table of the folder's `setup.toml`; `None` when there is none that can be read.
pub fn folder_head(disk: &Disk, target: &Path) -> Result<Option<Head>> {
    let Some(folder) = Dest::find(disk, target)? else { return Ok(None) };
    // A file the user broke is replaced or left alone by the caller; it just names nothing.
    let bytes = folder.document(SETUP).ok().flatten();
    Ok(bytes.and_then(|bytes| head(&parse_document(&bytes, SETUP).ok()?).ok()))
}

/// What a folder export did.
#[derive(Debug)]
pub struct Written {
    pub bytes: u64,
    /// The user's edits that this export replaced or removed, sorted by name.
    pub edited: Vec<String>,
}

/// A lock of this kind is not read, so it cannot say what the last export wrote.
fn unreadable_lock(error: &anyhow::Error) -> bool {
    error.downcast_ref::<Fail>().is_some_and(|fail| ["merge-marks", "bad-toml", "too-deep"].contains(&fail.code))
}

/// Writes the folder form, touching only names that an earlier export wrote.
pub fn write_folder(setup: &Setup, target: &Path, force: bool) -> Result<Written> {
    write_folder_on(&Disk::default(), setup, target, force, &[])
}

/// `write_folder` through `disk`. `known` are names the caller wrote there itself: with `force` they are ours also
/// when the lock no longer lists them or cannot be read.
pub fn write_folder_on(disk: &Disk, setup: &Setup, target: &Path, force: bool, known: &[String]) -> Result<Written> {
    let documents = documents(setup)?;
    disk.step("mkdir", target)?;
    std::fs::create_dir_all(target).with_context(|| format!("cannot create the folder {}", target.display()))?;
    let folder = Dest::open(disk, target)?;
    disk.step("list", target)?;
    let present = sorted(&folder.root)?;
    let mut before = folder.written_before();
    if force && !known.is_empty() && before.as_ref().is_err_and(unreadable_lock) {
        before = Ok(BTreeMap::new());
    }
    // An export stopped before its setup.toml left only an unfinished lock; that folder is ours too.
    let ours =
        present.iter().any(|name| name == SETUP) || before.as_ref().is_ok_and(|old| old.values().any(String::is_empty));
    // Dot-names at the top, such as `.git`, are the user's: they are neither counted nor touched.
    if !ours && present.iter().any(|name| !name.as_bytes().starts_with(b".")) {
        let message = format!("{} is not empty and holds no setup.", target.display());
        return Err(Fail::new("folder-not-empty", message, "Choose an empty folder.").into());
    }
    if ours && !force {
        return Err(exists(target));
    }
    let mut old = before?;
    if ours {
        old.entry(SETUP.to_owned()).or_default();
    }
    if force {
        for name in known.iter().filter(|name| check_name(name).is_ok() && *name != LOCK) {
            old.entry(name.clone()).or_default();
        }
    }
    for (name, checksum) in &documents.checksums {
        if !old.contains_key(name) && ![String::new(), checksum.clone()].contains(&folder.checksum(name)?) {
            return Err(conflict(name));
        }
    }
    for name in old.keys() {
        folder.parent_of(name, false)?;
    }
    let edited = folder.edited_since(&old, &documents.checksums)?;
    // Until the last step the lock names old and new files, so a run that was stopped can be run again.
    let both: BTreeMap<String, String> =
        old.keys().chain(documents.checksums.keys()).map(|name| (name.clone(), String::new())).collect();
    folder.replace(LOCK, &lock_toml(&setup.lock, &both, &documents.exec)?)?;
    let mut size = 0;
    for (name, blob) in &setup.files {
        let bytes = content(name, blob)?;
        folder.replace(name, &bytes)?;
        size += bytes.len() as u64;
    }
    folder.replace(SETUP, &documents.setup)?;
    for name in old.keys().filter(|name| !documents.checksums.contains_key(*name)) {
        folder.remove(name)?;
    }
    folder.replace(LOCK, &documents.lock)?;
    Ok(Written { bytes: size + (documents.setup.len() + documents.lock.len()) as u64, edited })
}

/// An opened setup, not yet read.
#[derive(Debug)]
pub enum Input {
    Tar(File),
    /// Entry name, open file and size, `setup.toml` first.
    Folder(Vec<(String, File, u64)>),
}

fn link() -> anyhow::Error {
    refuse("link", "The setup holds a link; only plain files are read.")
}

fn special() -> anyhow::Error {
    refuse("special-file", "The setup holds something that is not a plain file.")
}

struct Listing {
    files: Vec<(String, File, u64)>,
    folders: usize,
}

impl Listing {
    fn add(&mut self, dir: &OwnedFd, leaf: &OsStr, name: String) -> Result<()> {
        match open_at(dir, leaf)? {
            None => Ok(()),
            Some(Found::File(file, size)) => {
                check_name(&name)?;
                if self.files.len() >= MAX_ENTRIES {
                    return Err(refuse("too-many", "The setup holds too many files."));
                }
                self.files.push((name, file, size));
                Ok(())
            }
            Some(Found::Dir(inner)) => self.walk(&inner, &name),
            Some(Found::Link) => Err(link()),
            Some(Found::Special) => Err(special()),
        }
    }

    fn walk(&mut self, dir: &OwnedFd, name: &str) -> Result<()> {
        self.folders += 1;
        if self.folders > MAX_ENTRIES {
            return Err(refuse("too-many", "The setup holds too many folders."));
        }
        for leaf in sorted(dir)? {
            let text = leaf.to_str().ok_or_else(|| refuse("bad-name", "The setup holds a name that is not text."))?;
            let child = format!("{name}/{text}");
            if child.len() > MAX_NAME {
                return Err(refuse("bad-name", "The setup holds a file name that is too long."));
            }
            self.add(dir, &leaf, child)?;
        }
        Ok(())
    }
}

/// A folder's files are all opened here: nothing can be opened after the sandbox starts.
fn open_folder(path: &Path) -> Result<Input> {
    let limit = getrlimit(Resource::Nofile);
    let most = limit.maximum.unwrap_or(1 << 16);
    setrlimit(Resource::Nofile, Rlimit { current: Some(most), maximum: limit.maximum })?;
    let root = open_dir(path)?;
    let mut listing = Listing { files: Vec::new(), folders: 0 };
    // Anything else at the top, such as `.git` or a readme, belongs to the user.
    for top in [SETUP, LOCK] {
        listing.add(&root, OsStr::new(top), top.to_owned())?;
    }
    for top in ["files", "images"] {
        match open_at(&root, OsStr::new(top))? {
            None => {}
            Some(Found::Dir(dir)) => listing.walk(&dir, top)?,
            Some(Found::Link) => return Err(link()),
            Some(_) => return Err(special()),
        }
    }
    Ok(Input::Folder(listing.files))
}

pub fn open(path: &Path) -> Result<Input> {
    let missing = || Fail::not_found(format!("{} does not exist.", path.display()));
    let meta = path.metadata().map_err(|_| missing())?;
    if meta.is_dir() {
        return open_folder(path);
    }
    let not_a_setup = || refuse("not-a-setup", format!("{} is not a setup file.", path.display()));
    let flags = OFlags::RDONLY | OFlags::NONBLOCK | OFlags::CLOEXEC;
    let file = File::from(rustix::fs::open(path, flags, Mode::empty()).map_err(|_| missing())?);
    if file.metadata()?.is_file() { Ok(Input::Tar(file)) } else { Err(not_a_setup()) }
}

#[derive(Default)]
struct Collect {
    count: usize,
    total: u64,
    setup: Option<(Vec<u8>, Table)>,
    lock: Option<Vec<u8>>,
    head: Head,
    files: BTreeMap<String, Blob>,
    /// Whether the files' bytes are held; else only their checksums.
    keep: bool,
}

impl Collect {
    fn take(&mut self, name: &str, size: u64, reader: &mut dyn Read) -> Result<()> {
        check_name(name)?;
        let document = name == SETUP || name == LOCK;
        if (name == SETUP && self.setup.is_some())
            || (name == LOCK && self.lock.is_some())
            || self.files.contains_key(name)
        {
            return Err(refuse("duplicate", format!("The setup holds {name} twice.")));
        }
        self.count += 1;
        if self.count > MAX_ENTRIES {
            return Err(refuse("too-many", "The setup holds too many files."));
        }
        self.total = self.total.saturating_add(size);
        if self.total > MAX_BYTES || (document && size > MAX_DOCUMENT) {
            return Err(refuse("too-large", format!("{name} is larger than a setup may be.")));
        }
        if document {
            let mut bytes = Vec::new();
            reader.take(size).read_to_end(&mut bytes).map_err(|_| damaged())?;
            if bytes.len() as u64 != size {
                return Err(truncated());
            }
            if name == LOCK {
                self.lock = Some(bytes);
                return Ok(());
            }
            let table = parse_document(&bytes, SETUP)?;
            self.head = head(&table)?;
            self.setup = Some((bytes, table));
            return Ok(());
        }
        // Merge marks are a matter of text: a picture or a file that holds a zero byte is none.
        let text = !name.starts_with("images/");
        let separator = is_structured(name);
        let mut marks = Marks::default();
        let mut binary = false;
        let mut hash = Sha256::new();
        let mut buffer = vec![0; 64 << 10];
        let mut read = 0;
        let mut reader = reader.take(size);
        let mut kept = Vec::new();
        loop {
            let got = reader.read(&mut buffer).map_err(|_| damaged())?;
            if got == 0 {
                break;
            }
            if text {
                binary |= buffer[..got].contains(&0);
                marks.push(&buffer[..got], separator);
            }
            hash.update(&buffer[..got]);
            read += got as u64;
            if self.keep {
                kept.extend_from_slice(&buffer[..got]);
            }
        }
        if read != size {
            return Err(truncated());
        }
        marks.end(separator);
        if marks.found && !binary {
            return Err(merge_marks(name));
        }
        let checksum = hex(&hash.finalize());
        if let Some(image) = name.strip_prefix("images/")
            && !image.starts_with(&checksum[..16])
        {
            return Err(refuse("checksum", format!("{name} does not match its checksum.")));
        }
        let data = if self.keep { Data::Bytes(kept) } else { Data::Unread };
        self.files.insert(name.to_owned(), Blob { sha256: checksum, size, data, exec: false });
        Ok(())
    }

    /// A folder is meant to be edited by hand, so what no longer matches its lock is listed; an archive is refused.
    fn finish(mut self, scopes: &Scopes, folder: bool, stopped: bool) -> Result<Setup> {
        let lock_bytes = self.lock.take();
        let lock_checksum = lock_bytes.as_deref().map(sha256);
        let lock = lock_bytes.map(|bytes| parse_document(&bytes, LOCK)).transpose()?;
        if !stopped && lock.as_ref().is_some_and(unfinished) {
            let message = "The last export into this folder did not finish.";
            return Err(Fail::new("unfinished", message, "Export into this folder again.").into());
        }
        let Some((setup, mut table)) = self.setup.take() else {
            return Err(refuse("not-a-setup", "There is no setup.toml: this is not a setup."));
        };
        let Some(mut lock) = lock else {
            return Err(refuse("no-lock", "setup.lock is missing."));
        };
        let unclaimed = |name: &&String| name.starts_with("files/") && scopes.file_part(name).is_none();
        // An archive can name a file where it also names a folder; no disk can hold that.
        let below_a_file = |name: &&String| name.match_indices('/').any(|(at, _)| self.files.contains_key(&name[..at]));
        if let Some(name) = self.files.keys().find(|name| unclaimed(name) || below_a_file(name)) {
            return Err(bad_name(name));
        }
        let Some(Value::Table(listed)) = lock.remove("files") else { return Err(bad_setup(LOCK)) };
        let exec = match lock.remove("exec") {
            None => Vec::new(),
            Some(value) => names(&value).ok_or_else(|| bad_setup(LOCK))?,
        };
        for name in exec {
            match self.files.get_mut(&name).filter(|_| name.starts_with(own::PREFIX)) {
                Some(blob) => blob.exec = true,
                // A folder is edited by hand: the line of a file that was deleted may stay.
                None if folder => {}
                None => return Err(bad_setup(LOCK)),
            }
        }
        table.remove("setup");
        let mut plain = |name: &str| match table.remove(name) {
            None => Ok(Table::new()),
            Some(Value::Table(table)) => Ok(table),
            Some(_) => Err(bad_setup(SETUP)),
        };
        let (apps, system) = (plain("apps")?, plain("system")?);
        let apps = Apps::from_table(&apps)?;
        System::check_table(&system)?;
        let chosen = trees(table, SETUP)?;
        let lock = trees(lock, LOCK)?;
        let checksum = sha256(&setup);
        let present = self.files.iter().map(|(name, blob)| (name.as_str(), blob.sha256.as_str()));
        let mut edited = BTreeSet::new();
        for (name, checksum) in present.chain([(SETUP, checksum.as_str())]) {
            let expected = listed.get(name).and_then(Value::as_str);
            if expected == Some(checksum) {
                continue;
            }
            if !folder {
                return Err(match expected {
                    None => refuse("extra-file", format!("{name} is not listed in setup.lock.")),
                    Some(_) => refuse("checksum", format!("{name} does not match its checksum.")),
                });
            }
            edited.insert(name.to_owned());
        }
        for name in listed.keys().filter(|name| *name != SETUP && !self.files.contains_key(*name)) {
            if !folder {
                return Err(refuse("missing-file", "A file named in setup.lock is missing."));
            }
            check_name(name)?;
            edited.insert(name.clone());
        }
        let edited = edited.into_iter().collect();
        let mut read = BTreeMap::new();
        if folder {
            read.extend(listed.keys().map(|name| (name.clone(), String::new())));
            read.extend(self.files.iter().map(|(name, blob)| (name.clone(), blob.sha256.clone())));
            read.insert(SETUP.to_owned(), checksum);
            read.extend(lock_checksum.map(|checksum| (LOCK.to_owned(), checksum)));
        }
        Ok(Setup { head: self.head, trees: chosen, lock, files: self.files, apps, system, edited, read })
    }
}

/// The lock of an export that was stopped names its files without checksums.
fn unfinished(lock: &Table) -> bool {
    let files = lock.get("files").and_then(Value::as_table);
    files.is_some_and(|files| files.values().any(|checksum| checksum.as_str() == Some("")))
}

fn bad_setup(name: &str) -> anyhow::Error {
    refuse("bad-setup", format!("{name} is not laid out as a setup."))
}

fn names(value: &Value) -> Option<Vec<String>> {
    value.as_array()?.iter().map(|name| name.as_str().map(str::to_owned)).collect()
}

/// The refusal of what only a newer Andromeda reads in full.
pub(crate) fn newer() -> Fail {
    Fail::new("newer-format", "This setup was made by a newer Andromeda.", "Update Andromeda.")
}

fn head(document: &Table) -> Result<Head> {
    let bad = || bad_setup(SETUP);
    let table = document.get("setup").and_then(Value::as_table).ok_or_else(bad)?;
    let format = table.get("format").and_then(Value::as_integer).filter(|&f| f >= 1).ok_or_else(bad)?;
    if format > FORMAT {
        return Err(newer().into());
    }
    let text = |key: &str| table.get(key).and_then(Value::as_str).map(str::to_owned).ok_or_else(bad);
    let parts = table.get("parts").and_then(Value::as_array).ok_or_else(bad)?;
    let parts = parts.iter().map(Value::as_str).collect::<Option<Vec<_>>>().ok_or_else(bad)?;
    let parts = parts.into_iter().map(Part::from_name).collect::<Option<_>>().ok_or_else(newer)?;
    let version = table.get("version").and_then(Value::as_table).ok_or_else(bad)?;
    let version =
        version.iter().map(|(k, v)| Some((k.clone(), v.as_integer()?))).collect::<Option<_>>().ok_or_else(bad)?;
    let screens = match table.get("screens") {
        None => BTreeMap::new(),
        Some(screens) => {
            let screens = screens.as_table().ok_or_else(bad)?;
            screens
                .iter()
                .map(|(k, v)| Some((k.clone(), v.as_str()?.to_owned())))
                .collect::<Option<_>>()
                .ok_or_else(bad)?
        }
    };
    let created = match table.get("created") {
        None => None,
        Some(created) => Some(*created.as_datetime().ok_or_else(bad)?),
    };
    let own = match table.get("own") {
        None => Vec::new(),
        Some(own) => names(own)
            .filter(|own| own.iter().all(|path| check_name(&format!("{}{path}", own::PREFIX)).is_ok()))
            .ok_or_else(bad)?,
    };
    Ok(Head { name: text("name")?, created, andromeda: text("andromeda")?, parts, version, screens, own })
}

fn trees(document: Table, name: &str) -> Result<Trees> {
    let mut out = Trees::new();
    for (owner, value) in document {
        let Value::Table(table) = value else { return Err(bad_setup(name)) };
        if owner == "compositor" || owner == "shell" {
            out.insert(owner, table);
        } else if owner == "app" {
            for (app, value) in table {
                let Value::Table(table) = value else { return Err(bad_setup(name)) };
                out.insert(format!("app.{app}"), table);
            }
        } else {
            return Err(bad_setup(name));
        }
    }
    if out.values().any(|tree| deepest(tree) > MAX_DEPTH) {
        return Err(too_deep(name));
    }
    Ok(out)
}

struct Counted {
    file: File,
    read: u64,
}

impl Read for Counted {
    fn read(&mut self, buffer: &mut [u8]) -> io::Result<usize> {
        let got = self.file.read(buffer)?;
        self.read += got as u64;
        Ok(got)
    }
}

fn read_tar(file: File, collect: &mut Collect) -> Result<()> {
    let mut archive = tar::Archive::new(Counted { file, read: 0 });
    let mut long_name: Option<Vec<u8>> = None;
    let mut end = 0;
    // Raw: the archive library would hold any length of an extension header in memory.
    for entry in archive.entries().map_err(|_| damaged())?.raw(true) {
        let mut entry = entry.map_err(|_| damaged())?;
        let size = entry.size();
        if size > MAX_BYTES {
            return Err(refuse("too-large", "The setup holds a file larger than a setup may be."));
        }
        end = entry.raw_file_position() + size.next_multiple_of(512);
        let kind = entry.header().entry_type();
        if kind.is_gnu_longname() {
            let mut name = Vec::new();
            if size > MAX_NAME as u64 + 1 {
                return Err(refuse("bad-name", "The setup holds a file name that is too long."));
            }
            entry.read_to_end(&mut name).map_err(|_| damaged())?;
            if name.last() == Some(&0) {
                name.pop();
            }
            long_name = Some(name);
            continue;
        }
        let name = long_name.take().unwrap_or_else(|| entry.path_bytes().into_owned());
        if kind.is_dir() {
            continue;
        }
        if kind.is_symlink() || kind.is_hard_link() {
            return Err(link());
        }
        if !kind.is_file() {
            return Err(special());
        }
        let name =
            String::from_utf8(name).map_err(|_| refuse("bad-name", "The setup holds a name that is not text."))?;
        collect.take(&name, size, &mut entry)?;
    }
    // Two empty blocks close an archive; the library stops after one, and without both the file was cut off.
    let mut rest = archive.into_inner();
    let mut second = [1; 512];
    if rest.read != end + 512 || rest.read_exact(&mut second).is_err() || second != [0; 512] {
        return Err(truncated());
    }
    Ok(())
}

/// Reads and checks a setup. Pictures and files are only hashed.
pub fn read(input: Input, scopes: &Scopes) -> Result<Setup> {
    read_into(input, scopes, false, false)
}

/// As `read`, with the bytes of every picture and file, for a setup that is applied.
pub fn read_whole(input: Input, scopes: &Scopes) -> Result<Setup> {
    read_into(input, scopes, true, false)
}

/// As `read_whole`, also for a folder that a stopped export left unfinished.
pub fn read_stopped(input: Input, scopes: &Scopes) -> Result<Setup> {
    read_into(input, scopes, true, true)
}

fn read_into(input: Input, scopes: &Scopes, keep: bool, stopped: bool) -> Result<Setup> {
    let mut collect = Collect { keep, ..Collect::default() };
    let folder = matches!(input, Input::Folder(_));
    match input {
        Input::Tar(file) => read_tar(file, &mut collect)?,
        Input::Folder(files) => {
            for (name, mut file, size) in files {
                collect.take(&name, size, &mut file)?;
            }
        }
    }
    collect.finish(scopes, folder, stopped)
}

/// Starts what the `read-in` child prints for a setup it has read; an error is printed as JSON instead.
pub const STREAM: &[u8; 8] = b"andset1\n";

fn record(out: &mut impl Write, name: &str, bytes: &[u8]) -> io::Result<()> {
    let length = u32::try_from(name.len()).map_err(io::Error::other)?;
    out.write_all(&length.to_le_bytes())?;
    out.write_all(name.as_bytes())?;
    out.write_all(&(bytes.len() as u64).to_le_bytes())?;
    out.write_all(bytes)
}

/// Writes a setup read with `read_whole`: the names changed by hand, the checksums of what was read, then the two
/// documents as we write them and every file, each with its length first. An empty name ends a list.
pub fn send(setup: &Setup, out: &mut impl Write) -> Result<()> {
    let documents = documents(setup)?;
    out.write_all(STREAM)?;
    for name in &setup.edited {
        record(out, name, &[])?;
    }
    record(out, "", &[])?;
    for (name, checksum) in &setup.read {
        record(out, name, checksum.as_bytes())?;
    }
    record(out, "", &[])?;
    record(out, SETUP, &documents.setup)?;
    record(out, LOCK, &documents.lock)?;
    for (name, blob) in &setup.files {
        record(out, name, &content(name, blob)?)?;
    }
    record(out, "", &[])?;
    Ok(())
}

fn record_head(input: &mut impl Read) -> Result<(String, u64)> {
    let mut length = [0; 4];
    input.read_exact(&mut length).map_err(|_| truncated())?;
    let length = u32::from_le_bytes(length) as usize;
    if length > MAX_NAME {
        return Err(damaged());
    }
    let mut name = vec![0; length];
    let mut size = [0; 8];
    input.read_exact(&mut name).and_then(|()| input.read_exact(&mut size)).map_err(|_| truncated())?;
    Ok((String::from_utf8(name).map_err(|_| damaged())?, u64::from_le_bytes(size)))
}

/// The rest of what `send` wrote, after `STREAM`. Names, sizes and checksums are checked as for a setup file.
pub fn receive(input: &mut impl Read, scopes: &Scopes) -> Result<Setup> {
    let mut edited = Vec::new();
    loop {
        let (name, size) = record_head(input)?;
        if name.is_empty() {
            break;
        }
        check_name(&name)?;
        if size != 0 || edited.len() >= MAX_ENTRIES {
            return Err(damaged());
        }
        edited.push(name);
    }
    let mut read = BTreeMap::new();
    loop {
        let (name, size) = record_head(input)?;
        if name.is_empty() {
            break;
        }
        check_name(&name)?;
        if !(size == 0 || size == 64) || read.len() >= MAX_ENTRIES {
            return Err(damaged());
        }
        let mut checksum = String::new();
        input.take(size).read_to_string(&mut checksum).map_err(|_| damaged())?;
        if checksum.len() as u64 != size {
            return Err(truncated());
        }
        read.insert(name, checksum);
    }
    let mut collect = Collect { keep: true, ..Collect::default() };
    loop {
        let (name, size) = record_head(input)?;
        if name.is_empty() {
            break;
        }
        collect.take(&name, size, input)?;
    }
    let mut setup = collect.finish(scopes, false, false)?;
    setup.edited = edited;
    setup.read = read;
    Ok(setup)
}
