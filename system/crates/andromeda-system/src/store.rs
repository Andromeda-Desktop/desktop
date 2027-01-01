//! Small state files of the system parts. A file that cannot be read is never replaced by an empty one: a damaged
//! one is kept as `<name>.broken` before the first write in its place, and after a read error nothing is written.
//! Every write runs on one thread of its own, in the order asked, so a slow disk does not stop the daemon.

use std::collections::VecDeque;
use std::fs::{self, File, OpenOptions, Permissions};
use std::io::{self, Write};
use std::path::{Path, PathBuf};
use std::sync::atomic::{AtomicU64, Ordering};
use std::sync::{Arc, LazyLock, Mutex, PoisonError, mpsc};
use std::time::Duration;

use tokio::sync::oneshot;

/// What a caller's parser made of the bytes of a file. The text says what is wrong with them.
pub enum Parsed<T> {
    Whole(T),
    /// The good entries of a file with bad ones, which a rewrite drops.
    Partial(T, String),
    /// Not this kind of file, or of a version this program does not know.
    Damaged(String),
    /// Damaged, and a person writes this file: it is never written over.
    Refused(String),
}

/// What the next write of a file must do first.
enum State {
    Free,
    /// The file is damaged and not yet moved.
    KeepFirst,
    /// The file may not hold what the caller holds, so it takes a whole write.
    Behind,
    /// It could not be read: nothing is written.
    Unreadable,
    /// A damaged file that stays: a write is an error.
    Refused(String),
}

/// One file as the writer sees it.
struct Target {
    path: PathBuf,
    state: State,
}

enum Change {
    Whole(Vec<u8>),
    /// A line to add, and the whole file with it.
    Line(String, Vec<u8>),
}

/// `Ok(false)`: the file could not be read, so it stays as it is.
type Outcome = Result<bool, String>;

enum Job {
    Write {
        target: Arc<Mutex<Target>>,
        change: Change,
        told: Vec<oneshot::Sender<Outcome>>,
    },
    /// Answered once every job before it is done.
    Reached(mpsc::SyncSender<()>),
}

static WRITER: LazyLock<mpsc::Sender<Job>> = LazyLock::new(|| {
    let (jobs, queue) = mpsc::channel();
    std::thread::spawn(move || run(&queue));
    jobs
});

fn send(job: Job) {
    if WRITER.send(job).is_err() {
        log::error!("the writer of state files is gone");
    }
}

fn run(queue: &mpsc::Receiver<Job>) {
    let mut waiting = VecDeque::new();
    while let Some(job) = waiting.pop_front().or_else(|| queue.recv().ok()) {
        waiting.extend(queue.try_iter());
        match job {
            Job::Write { target, change, mut told } => {
                // A whole write of the same file asked right after holds all of this one, so only it runs.
                if let Some(Job::Write { target: next, change: Change::Whole(_), told: later }) = waiting.front_mut()
                    && Arc::ptr_eq(&target, next)
                {
                    later.append(&mut told);
                    continue;
                }
                let mut target = target.lock().unwrap_or_else(PoisonError::into_inner);
                let outcome = target.apply(change).map_err(|e| {
                    log::warn!("{}: {e}", target.path.display());
                    e.to_string()
                });
                for tell in told {
                    // Nobody waits for most writes.
                    _ = tell.send(outcome.clone());
                }
            }
            // The one who asked may have stopped waiting.
            Job::Reached(reached) => _ = reached.send(()),
        }
    }
}

/// Waits until every write asked for so far is done, at most `bound`. A daemon that stops calls it last.
pub fn finish(bound: Duration) -> bool {
    let (reached, arrived) = mpsc::sync_channel(1);
    send(Job::Reached(reached));
    arrived.recv_timeout(bound).is_ok()
}

/// Stops the writer at this point of its queue until the signal is taken.
#[cfg(test)]
pub fn hold() -> mpsc::Receiver<()> {
    let (reached, arrived) = mpsc::sync_channel(0);
    send(Job::Reached(reached));
    arrived
}

/// Tells when a write is on disk. The write goes on when this is dropped.
pub struct Written(oneshot::Receiver<Outcome>);

impl Written {
    pub async fn done(self) -> Outcome {
        self.0.await.unwrap_or_else(|e| Err(e.to_string()))
    }

    /// Blocks: for threads outside the runtime.
    pub fn wait(self) -> Outcome {
        self.0.blocking_recv().unwrap_or_else(|e| Err(e.to_string()))
    }
}

/// A state file that was read, which is the only way to write it. Read a file again only once its writes are done.
pub struct StateFile(Arc<Mutex<Target>>);

impl StateFile {
    /// Reads `path`. `None`: there is no file, or nothing in it can be used.
    pub fn load<T>(path: PathBuf, parse: impl FnOnce(&[u8]) -> Parsed<T>) -> (Self, Option<T>) {
        let damaged = |why: String| {
            log::warn!("{}: {why}; it is kept as .broken before a write in its place", path.display());
            State::KeepFirst
        };
        let (state, value) = match fs::read(&path) {
            Ok(bytes) => match parse(&bytes) {
                Parsed::Whole(value) => (State::Free, Some(value)),
                Parsed::Partial(value, why) => (damaged(why), Some(value)),
                Parsed::Damaged(why) => (damaged(why), None),
                Parsed::Refused(why) => (State::Refused(why), None),
            },
            Err(e) if e.kind() == io::ErrorKind::NotFound => (State::Free, None),
            Err(e) => {
                log::warn!("{}: {e}; it is left as it is", path.display());
                (State::Unreadable, None)
            }
        };
        (Self(Arc::new(Mutex::new(Target { path, state }))), value)
    }

    /// Writes the whole file.
    pub fn replace(&self, bytes: Vec<u8>) -> Written {
        self.ask(Change::Whole(bytes))
    }

    /// Adds one line. When the file cannot take it as it is, `whole` (the line included) replaces the file.
    pub fn append(&self, line: String, whole: Vec<u8>) -> Written {
        self.ask(Change::Line(line, whole))
    }

    fn ask(&self, change: Change) -> Written {
        let (tell, written) = oneshot::channel();
        send(Job::Write { target: self.0.clone(), change, told: vec![tell] });
        Written(written)
    }
}

impl Target {
    fn apply(&mut self, change: Change) -> io::Result<bool> {
        match self.state {
            State::Unreadable => Ok(false),
            State::Refused(ref why) => Err(io::Error::new(io::ErrorKind::InvalidData, why.clone())),
            State::Free => match change {
                Change::Whole(bytes) => self.replace(&bytes),
                Change::Line(line, _) => self.add(&line),
            },
            State::KeepFirst | State::Behind => {
                let (Change::Whole(bytes) | Change::Line(_, bytes)) = change;
                self.replace(&bytes)
            }
        }
    }

    fn replace(&mut self, bytes: &[u8]) -> io::Result<bool> {
        let mode = fs::metadata(&self.path).ok().map(|m| m.permissions());
        if matches!(self.state, State::KeepFirst) {
            keep_aside(&self.path)?;
        }
        self.state = State::Behind;
        write_whole(&self.path, bytes, mode)?;
        self.state = State::Free;
        Ok(true)
    }

    fn add(&mut self, line: &str) -> io::Result<bool> {
        let added = OpenOptions::new()
            .create(true)
            .append(true)
            .open(&self.path)
            .and_then(|mut file| file.write_all(format!("{line}\n").as_bytes()));
        if added.is_err() {
            self.state = State::Behind;
        }
        added.map(|()| true)
    }
}

/// The bytes as a TOML file, or why they are none.
pub fn toml_table(bytes: &[u8]) -> Result<toml::Table, String> {
    let text = std::str::from_utf8(bytes).map_err(|e| e.to_string())?;
    text.parse::<toml::Table>().map_err(|e| e.to_string())
}

fn beside(path: &Path, suffix: &str) -> PathBuf {
    let mut name = path.as_os_str().to_owned();
    name.push(suffix);
    name.into()
}

/// Moves a damaged file to the first free `.broken` name, so earlier copies stay.
fn keep_aside(path: &Path) -> io::Result<()> {
    let mut number = 1_u32;
    let side = loop {
        let suffix = if number == 1 { ".broken".to_owned() } else { format!(".broken-{number}") };
        let side = beside(path, &suffix);
        match fs::symlink_metadata(&side) {
            Err(e) if e.kind() == io::ErrorKind::NotFound => break side,
            Err(e) => return Err(e),
            Ok(_) => number += 1,
        }
    };
    match fs::rename(path, &side) {
        Ok(()) => {
            log::warn!("{} was damaged; it is kept as {}", path.display(), side.display());
            Ok(())
        }
        Err(e) if e.kind() == io::ErrorKind::NotFound => Ok(()),
        Err(e) => {
            let why = format!("cannot keep the damaged {} as {}: {e}", path.display(), side.display());
            Err(io::Error::new(e.kind(), why))
        }
    }
}

/// A new file beside `path`, under a name nothing else has.
fn temporary(path: &Path) -> io::Result<(File, PathBuf)> {
    static NEXT: AtomicU64 = AtomicU64::new(0);
    loop {
        let name = beside(path, &format!(".{}-{}.tmp", std::process::id(), NEXT.fetch_add(1, Ordering::Relaxed)));
        match OpenOptions::new().write(true).create_new(true).open(&name) {
            Ok(file) => return Ok((file, name)),
            Err(e) if e.kind() == io::ErrorKind::AlreadyExists => {}
            Err(e) => return Err(e),
        }
    }
}

/// Temporary file, sync, rename, sync of the folder: a power loss leaves the old file or the new one.
fn write_whole(path: &Path, bytes: &[u8], mode: Option<Permissions>) -> io::Result<()> {
    let (mut file, temporary) = temporary(path)?;
    let written = mode
        .map_or(Ok(()), |mode| file.set_permissions(mode))
        .and_then(|()| file.write_all(bytes))
        .and_then(|()| file.sync_all())
        .and_then(|()| fs::rename(&temporary, path));
    if written.is_err()
        && let Err(e) = fs::remove_file(&temporary)
    {
        log::warn!("{}: {e}", temporary.display());
    }
    written?;
    let folder = path.parent().filter(|p| !p.as_os_str().is_empty()).unwrap_or(Path::new("."));
    File::open(folder)?.sync_all()
}

#[cfg(test)]
#[allow(clippy::unwrap_used)]
mod tests {
    use std::fs;
    use std::os::unix::fs::PermissionsExt;
    use std::path::{Path, PathBuf};
    use std::time::Duration;

    use super::{Parsed, StateFile, finish, hold, toml_table};

    const WAIT: Duration = Duration::from_secs(10);

    fn folder(name: &str) -> PathBuf {
        let dir = std::env::temp_dir().join(format!("andromeda-store-{name}-{}", std::process::id()));
        let _ = fs::remove_dir_all(&dir);
        fs::create_dir_all(&dir).unwrap();
        dir
    }

    fn load(path: &Path) -> (StateFile, Option<toml::Table>) {
        StateFile::load(path.to_owned(), |bytes| match toml_table(bytes) {
            Ok(table) => Parsed::Whole(table),
            Err(why) => Parsed::Damaged(why),
        })
    }

    fn chmod(path: &Path, mode: u32) {
        fs::set_permissions(path, fs::Permissions::from_mode(mode)).unwrap();
    }

    #[test]
    fn each_damaged_file_is_kept_byte_for_byte_beside_the_new_one() {
        let dir = folder("damaged");
        let path = dir.join("knobs.toml");
        let (broken, second) = (dir.join("knobs.toml.broken"), dir.join("knobs.toml.broken-2"));
        let first: &[u8] = b"a = \xff\n[";
        fs::write(&path, first).unwrap();
        let (file, table) = load(&path);
        assert_eq!(table, None);
        assert_eq!(file.replace(b"a = 1\n".to_vec()).wait(), Ok(true));
        assert_eq!(fs::read(&path).unwrap(), b"a = 1\n");
        assert_eq!(fs::read(&broken).unwrap(), first);

        fs::write(&path, "b = [").unwrap();
        assert_eq!(load(&path).0.replace(b"b = 2\n".to_vec()).wait(), Ok(true));
        assert_eq!(fs::read(&path).unwrap(), b"b = 2\n");
        assert_eq!(fs::read(&second).unwrap(), b"b = [");
        assert_eq!(fs::read(&broken).unwrap(), first);
        assert_eq!(fs::read_dir(&dir).unwrap().count(), 3);
        fs::remove_dir_all(dir).unwrap();
    }

    #[test]
    fn a_file_that_cannot_be_read_is_left_as_it_is() {
        let dir = folder("unreadable");
        let path = dir.join("knobs.toml");
        fs::write(&path, "a = 1\n").unwrap();
        chmod(&path, 0o000);
        // Root reads it all the same.
        if fs::read(&path).is_err() {
            let (file, _) = load(&path);
            assert_eq!(file.replace(b"a = 2\n".to_vec()).wait(), Ok(false));
            assert_eq!(file.append("b = 3".to_owned(), Vec::new()).wait(), Ok(false));
            chmod(&path, 0o600);
            assert_eq!(fs::read(&path).unwrap(), b"a = 1\n");
            assert_eq!(fs::read_dir(&dir).unwrap().count(), 1);
        }
        fs::remove_dir_all(dir).unwrap();
    }

    #[test]
    fn nothing_is_written_while_the_damaged_file_cannot_be_moved() {
        let dir = folder("stuck");
        let path = dir.join("knobs.toml");
        fs::write(&path, "[").unwrap();
        let (file, _) = load(&path);
        chmod(&dir, 0o500);
        // Root writes into it all the same.
        if fs::write(dir.join("probe"), "").is_err() {
            file.replace(b"a = 1\n".to_vec()).wait().unwrap_err();
            assert_eq!(fs::read(&path).unwrap(), b"[");
            assert_eq!(fs::read_dir(&dir).unwrap().count(), 1);
            chmod(&dir, 0o700);
            assert_eq!(file.replace(b"a = 1\n".to_vec()).wait(), Ok(true));
            assert_eq!(fs::read(&path).unwrap(), b"a = 1\n");
            assert_eq!(fs::read(dir.join("knobs.toml.broken")).unwrap(), b"[");
        }
        chmod(&dir, 0o700);
        fs::remove_dir_all(dir).unwrap();
    }

    #[test]
    fn of_two_quick_writes_the_newer_one_stays_and_both_are_told() {
        let dir = folder("newest");
        let path = dir.join("knobs.toml");
        let (file, _) = load(&path);
        let held = hold();
        let older = file.replace(b"a = 1\n".to_vec());
        let newer = file.replace(b"a = 2\n".to_vec());
        assert!(!path.exists());
        held.recv().unwrap();
        assert_eq!(older.wait(), Ok(true));
        assert_eq!(newer.wait(), Ok(true));
        assert_eq!(fs::read(&path).unwrap(), b"a = 2\n");
        fs::remove_dir_all(dir).unwrap();
    }

    #[test]
    fn waiting_lines_are_neither_lost_nor_doubled() {
        let dir = folder("lines");
        let path = dir.join("plugs.jsonl");
        let (file, _) = load(&path);
        let held = hold();
        file.append("1".to_owned(), b"1\n".to_vec());
        file.replace(b"1\n".to_vec());
        file.append("2".to_owned(), b"1\n2\n".to_vec());
        let last = file.append("3".to_owned(), b"1\n2\n3\n".to_vec());
        held.recv().unwrap();
        assert_eq!(last.wait(), Ok(true));
        assert_eq!(fs::read(&path).unwrap(), b"1\n2\n3\n");
        fs::remove_dir_all(dir).unwrap();
    }

    #[test]
    fn a_line_that_failed_is_written_with_the_next_one() {
        let dir = folder("append");
        let path = dir.join("plugs.jsonl");
        let (file, _) = load(&path);
        fs::create_dir(&path).unwrap();
        file.append("1".to_owned(), b"1\n".to_vec()).wait().unwrap_err();
        fs::remove_dir(&path).unwrap();
        assert_eq!(file.append("2".to_owned(), b"1\n2\n".to_vec()).wait(), Ok(true));
        assert_eq!(fs::read(&path).unwrap(), b"1\n2\n");
        fs::remove_dir_all(dir).unwrap();
    }

    #[test]
    fn a_stop_waits_for_the_write_that_waits() {
        let dir = folder("stop");
        let path = dir.join("knobs.toml");
        let (file, _) = load(&path);
        let held = hold();
        file.replace(b"a = 1\n".to_vec());
        assert!(!finish(Duration::ZERO));
        assert!(!path.exists());
        held.recv().unwrap();
        assert!(finish(WAIT));
        assert_eq!(fs::read(&path).unwrap(), b"a = 1\n");
        fs::remove_dir_all(dir).unwrap();
    }
}
