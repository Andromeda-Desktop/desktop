//! Crash capture: a ring of the last log lines and a panic hook that writes the report format of the C++ handler
//! (`protocol/crash_capture.h`) to `<dir>/<component>-<UTC time>-<pid>.txt`, read by `andromeda debug crashes`. The
//! system service and the root helpers write to `/var/lib/andromeda-system/crashes`; a user process to
//! `$XDG_STATE_HOME/andromeda/crashes`.

use std::fmt::Write as _;
use std::panic::PanicHookInfo;
use std::path::{Path, PathBuf};
use std::sync::{Mutex, TryLockError};
use std::time::{SystemTime, UNIX_EPOCH};

const RING_LINES: usize = 200;
/// Reports kept of one component.
const KEEP: usize = 10;

/// The last log lines; each slot's `String` is reused, so a steady state allocates nothing per line.
struct Ring {
    lines: Vec<String>,
    next: usize,
}

static RING: Mutex<Ring> = Mutex::new(Ring { lines: Vec::new(), next: 0 });

impl Ring {
    fn push(&mut self, line: &str) {
        if self.lines.len() < RING_LINES {
            self.lines.push(String::new());
        }
        let slot = &mut self.lines[self.next % RING_LINES];
        slot.clear();
        slot.push_str(line);
        self.next += 1;
    }

    /// Oldest first.
    fn ordered(&self) -> Vec<String> {
        let start = if self.lines.len() < RING_LINES { 0 } else { self.next % RING_LINES };
        (0..self.lines.len()).map(|i| self.lines[(start + i) % self.lines.len()].clone()).collect()
    }
}

struct RingLogger {
    inner: env_logger::Logger,
}

impl log::Log for RingLogger {
    fn enabled(&self, metadata: &log::Metadata<'_>) -> bool {
        self.inner.enabled(metadata)
    }

    fn log(&self, record: &log::Record<'_>) {
        if !self.inner.matches(record) {
            return;
        }
        self.inner.log(record);
        record_line(record.level(), record.target(), *record.args());
    }

    fn flush(&self) {
        self.inner.flush();
    }
}

/// A line without the paths of the user's own files: a report is handed over. The rest of the line goes with a path, since a
/// file name can hold anything, but not the system's error after it. Settings folders, which start with a dot, stay.
fn without_user_paths(line: &str) -> String {
    let home =
        std::env::var("HOME").ok().filter(|home| home.len() > 1).map(|home| format!("{}/", home.trim_end_matches('/')));
    let private = |at: usize| {
        let path = &line[at..];
        let inside = home.as_deref().and_then(|home| path.strip_prefix(home)).or_else(|| {
            let user = path.strip_prefix("/home/")?;
            Some(user.split_once('/')?.1)
        });
        inside.map_or_else(
            || ["/run/media/", "/media/", "/mnt/", "/tmp/"].iter().any(|folder| path.starts_with(folder)),
            |inside| !inside.is_empty() && !inside.starts_with('.'),
        )
    };
    let Some(at) = line.match_indices('/').map(|(at, _)| at).find(|&at| private(at)) else { return line.to_owned() };
    let error =
        line.rfind(": ").filter(|&end| end > at && line[end..].contains("(os error ")).map_or("", |end| &line[end..]);
    format!("{}…{error}", &line[..at])
}

/// Formats outside the lock, so a panic in a `Display` impl cannot happen while the ring is held. A logger never
/// blocks on the ring: a line logged while another thread holds it is dropped from the ring.
fn record_line(level: log::Level, target: &str, args: std::fmt::Arguments<'_>) {
    let secs = now_secs() % 86400;
    let line =
        format!("{:02}:{:02}:{:02} {} [{target}] {args}", secs / 3600, secs / 60 % 60, secs % 60, &level.as_str()[..1]);
    let line = without_user_paths(&line);
    if let Ok(mut ring) = RING.try_lock() {
        ring.push(&line);
    }
}

/// The ring's lines, oldest first; None when another thread holds it (the panic may have hit while it did).
fn ring_snapshot() -> Option<Vec<String>> {
    match RING.try_lock() {
        Ok(ring) => Some(ring.ordered()),
        Err(TryLockError::Poisoned(poisoned)) => Some(poisoned.into_inner().ordered()),
        Err(TryLockError::WouldBlock) => None,
    }
}

/// The release this was built for (the packages set `ANDROMEDA_VERSION`): `tools/trace-report.py` finds its symbols by it.
pub const VERSION: &str = match option_env!("ANDROMEDA_VERSION") {
    Some(version) if !version.is_empty() => version,
    _ => "dev",
};

/// Installs the `log_builder` logger behind the ring, and the panic hook. `component` names the program.
pub fn init(component: &'static str) {
    let inner = crate::log_builder().build();
    let filter = inner.filter();
    if log::set_boxed_logger(Box::new(RingLogger { inner })).is_ok() {
        log::set_max_level(filter);
    }
    let previous = std::panic::take_hook();
    std::panic::set_hook(Box::new(move |info| {
        write_report(component, info);
        previous(info);
    }));
}

/// Every place here is one that `andromeda debug crashes` reads. A root helper reports beside the system service, also
/// when it has a state directory of its own.
fn crash_dir(component: &str, root: bool, set: impl Fn(&str) -> Option<PathBuf>) -> Option<PathBuf> {
    if component == "andromeda-system"
        && let Some(state) = set("STATE_DIRECTORY")
    {
        return Some(state.join("crashes"));
    }
    if root {
        return Some("/var/lib/andromeda-system/crashes".into());
    }
    let state = set("XDG_STATE_HOME").or_else(|| Some(set("HOME")?.join(".local/state")));
    state.map(|state| state.join("andromeda/crashes"))
}

/// Deletes all but the newest `KEEP` reports of `component`; their names sort by time. The compositor clears out only a
/// user's reports (`protocol/run_record.h`).
fn prune(dir: &Path, component: &str) {
    let Ok(entries) = std::fs::read_dir(dir) else { return };
    let mut reports: Vec<PathBuf> = entries.flatten().map(|entry| entry.path()).collect();
    reports.retain(|path| {
        let name = path.file_name().unwrap_or_default().to_string_lossy();
        // "andromeda-system-20261112T101500Z-42.txt", not one of "andromeda-system-session".
        let time = name.strip_prefix(component).and_then(|rest| rest.strip_prefix('-'));
        name.ends_with(".txt") && time.is_some_and(|time| time.starts_with(|c: char| c.is_ascii_digit()))
    });
    reports.sort();
    for old in reports.iter().rev().skip(KEEP) {
        let _ = std::fs::remove_file(old);
    }
}

fn write_report(component: &str, info: &PanicHookInfo<'_>) {
    let set = |name: &str| std::env::var_os(name).filter(|value| !value.is_empty()).map(PathBuf::from);
    let Some(dir) = crash_dir(component, nix::unistd::geteuid().is_root(), set) else { return };
    let message = info
        .payload()
        .downcast_ref::<&str>()
        .map(|s| (*s).to_owned())
        .or_else(|| info.payload().downcast_ref::<String>().cloned())
        .unwrap_or_else(|| "<non-string panic payload>".to_owned());
    let location =
        info.location().map_or_else(|| "?".to_owned(), |l| format!("{}:{}:{}", l.file(), l.line(), l.column()));
    let time = now_secs();
    let pid = std::process::id();
    let path = dir.join(format!("{component}-{}-{pid}.txt", iso_time(time, true)));
    let text = build_report(component, time, &message, &location);
    if std::fs::create_dir_all(&dir).and_then(|()| std::fs::write(&path, text)).is_ok() {
        eprintln!("{component}: panic, crash report: {}", path.display());
        prune(&dir, component);
    }
}

fn build_report(component: &str, time: u64, message: &str, location: &str) -> String {
    let backtrace = std::backtrace::Backtrace::force_capture().to_string();
    let log = ring_snapshot().unwrap_or_else(|| vec!["(log ring held by another thread; lines omitted)".to_owned()]);
    let report = Report { component, version: VERSION, pid: std::process::id(), time, message, location };
    report.format(&backtrace, &log)
}

struct Report<'a> {
    component: &'a str,
    version: &'a str,
    pid: u32,
    time: u64,
    message: &'a str,
    location: &'a str,
}

impl Report<'_> {
    fn format(&self, backtrace: &str, log: &[String]) -> String {
        let mut out = String::new();
        let _ = writeln!(out, "component: {}", self.component);
        let _ = writeln!(out, "version: {}", self.version);
        let _ = writeln!(out, "pid: {}", self.pid);
        let _ = writeln!(out, "signal: panic");
        let _ = writeln!(out, "time: {}", iso_time(self.time, false));
        let _ = writeln!(out, "message: {}", without_user_paths(&self.message.replace('\n', " ")));
        let _ = writeln!(out, "location: {}", self.location);
        out.push_str("backtrace:\n");
        for line in backtrace.lines() {
            let _ = writeln!(out, "{line}");
        }
        out.push_str("log:\n");
        for line in log {
            let _ = writeln!(out, "{line}");
        }
        out
    }
}

pub fn now_secs() -> u64 {
    SystemTime::now().duration_since(UNIX_EPOCH).map_or(0, |d| d.as_secs())
}

/// UTC; `basic` is 20261112T101500Z (file names), else 2026-11-12T10:15:00Z.
pub fn iso_time(secs: u64, basic: bool) -> String {
    // Days since 1970-01-01 to a civil date (Howard Hinnant's algorithm).
    let days = i64::try_from(secs / 86400).unwrap_or(0) + 719_468;
    let era = days.div_euclid(146_097);
    let doe = days - era * 146_097;
    let yoe = (doe - doe / 1460 + doe / 36524 - doe / 146_096) / 365;
    let doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    let mp = (5 * doy + 2) / 153;
    let day = doy - (153 * mp + 2) / 5 + 1;
    let month = if mp < 10 { mp + 3 } else { mp - 9 };
    let year = yoe + era * 400 + i64::from(month <= 2);
    let tod = secs % 86400;
    let (hh, mm, ss) = (tod / 3600, tod / 60 % 60, tod % 60);
    if basic {
        format!("{year:04}{month:02}{day:02}T{hh:02}{mm:02}{ss:02}Z")
    } else {
        format!("{year:04}-{month:02}-{day:02}T{hh:02}:{mm:02}:{ss:02}Z")
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn report_has_the_crash_file_fields_in_order() {
        let report = Report {
            component: "andromeda-system",
            version: "1.2.3",
            pid: 42,
            time: 1_794_478_500,
            message: "index out of bounds\nsecond line",
            location: "src/battery.rs:10:5",
        };
        let text =
            report.format("   0: andromeda_system::battery::run\n   1: main", &["10:00:00 W [battery] low".to_owned()]);
        assert_eq!(
            text,
            "component: andromeda-system\nversion: 1.2.3\npid: 42\nsignal: panic\ntime: 2026-11-12T10:15:00Z\n\
             message: index out of bounds second line\nlocation: src/battery.rs:10:5\nbacktrace:\n\
             \x20  0: andromeda_system::battery::run\n   1: main\nlog:\n10:00:00 W [battery] low\n"
        );
        assert_eq!(iso_time(1_794_478_500, true), "20261112T101500Z");
    }

    #[test]
    fn a_report_names_no_file_of_the_user() {
        let clean = without_user_paths;
        assert_eq!(
            clean("open /home/asha/Tax: 1.pdf: No such file or directory (os error 2)"),
            "open …: No such file or directory (os error 2)"
        );
        assert_eq!(clean("copied \"/run/media/asha/KEYS/a\" to b"), "copied \"…");
        assert_eq!(clean("read /home/asha/.config/andromeda/a.toml"), "read /home/asha/.config/andromeda/a.toml");
        assert_eq!(clean("/usr/share/a and /sys/class/b: 3/4"), "/usr/share/a and /sys/class/b: 3/4");
    }

    #[test]
    fn a_report_goes_where_it_is_read() {
        let set = |name: &str| match name {
            "STATE_DIRECTORY" => Some(PathBuf::from("/var/lib/andromeda-update")),
            "HOME" => Some(PathBuf::from("/home/asha")),
            _ => None,
        };
        let dir = |component, root| crash_dir(component, root, set);
        assert_eq!(dir("andromeda-update-helper", true), Some("/var/lib/andromeda-system/crashes".into()));
        assert_eq!(dir("andromeda-store", false), Some("/home/asha/.local/state/andromeda/crashes".into()));
        // Tests give the system service a state directory of theirs.
        assert_eq!(dir("andromeda-system", true), Some("/var/lib/andromeda-update/crashes".into()));
        assert_eq!(crash_dir("andromeda-system", true, |_| None), Some("/var/lib/andromeda-system/crashes".into()));
    }

    #[test]
    fn only_the_newest_reports_of_a_component_stay() -> std::io::Result<()> {
        let dir = std::env::temp_dir().join(format!("crash-prune-{}", std::process::id()));
        std::fs::create_dir_all(&dir)?;
        let report = |component: &str, day: usize| dir.join(format!("{component}-202612{day:02}T101500Z-42.txt"));
        for day in 1..=KEEP + 3 {
            std::fs::write(report("andromeda-system", day), "")?;
        }
        std::fs::write(report("andromeda-system-session", 1), "")?;
        std::fs::write(dir.join("boot-20261201T101500Z.txt"), "")?;
        prune(&dir, "andromeda-system");
        let kept: Vec<bool> = (1..=KEEP + 3).map(|day| report("andromeda-system", day).exists()).collect();
        let others = report("andromeda-system-session", 1).exists() && dir.join("boot-20261201T101500Z.txt").exists();
        std::fs::remove_dir_all(&dir)?;
        assert_eq!(kept, (1..=KEEP + 3).map(|day| day > 3).collect::<Vec<_>>());
        assert!(others, "a report of another component is gone");
        Ok(())
    }

    #[test]
    fn ring_keeps_the_last_lines_oldest_first() {
        let mut ring = Ring { lines: Vec::new(), next: 0 };
        for i in 0..RING_LINES + 5 {
            ring.push(&format!("line {i}"));
        }
        let lines = ring.ordered();
        assert_eq!(lines.len(), RING_LINES);
        assert_eq!(lines[0], "line 5");
        assert_eq!(lines[RING_LINES - 1], format!("line {}", RING_LINES + 4));
    }

    /// Stands in for the panic hook: builds the report from inside a log argument's `Display`, then panics there.
    struct ReportsThenPanics(std::sync::mpsc::Sender<String>);

    impl std::fmt::Display for ReportsThenPanics {
        fn fmt(&self, _: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
            let _ = self.0.send(build_report("display-test", 0, "display failed", "src/x.rs:1:1"));
            panic!("display failed");
        }
    }

    #[test]
    fn panic_inside_a_log_argument_still_writes_the_report() {
        let (send, receive) = std::sync::mpsc::channel();
        let logger = std::thread::spawn(move || {
            let argument = ReportsThenPanics(send);
            let _ = std::panic::catch_unwind(|| record_line(log::Level::Error, "test", format_args!("{argument}")));
            record_line(log::Level::Info, "test", format_args!("after the panic"));
        });
        let report = receive.recv_timeout(std::time::Duration::from_secs(5)).unwrap_or_default();
        assert!(report.starts_with("component: display-test\n"), "no report within 5 s: {report}");
        assert!(report.contains("\nlog:\n"));
        assert!(logger.join().is_ok());
        assert!(ring_snapshot().unwrap_or_default().iter().any(|l| l.ends_with("[test] after the panic")));
    }
}
