//! Apps that were closed because memory ran out. Three close them: the kernel and the memory guard (`jobs::end_one`),
//! which end one process, and systemd-oomd, which ends a whole unit. This names the units they hit and the app behind a
//! unit; session.rs tells the user.

use std::collections::BTreeSet;
use std::fs;
use std::path::{Path, PathBuf};
use std::time::Duration;

use rustix::event::{PollFd, PollFlags};
use tokio::sync::mpsc;
use zbus::Connection;

use andromeda_rt::logged::Logged as _;

/// What the user manager logs with `USER_UNIT=` once the kernel killed a process of a unit.
const KERNEL_KILL_ID: &str = "fe6faa94e7774663a0da52717891d8ef";
/// The manager logs a kill after it saw it itself, which takes a moment on a computer that is short of memory.
const LOGGED_AFTER: [Duration; 2] = [Duration::from_secs(1), Duration::from_secs(5)];
/// How far back the log is read: the waits above, and a computer that stood still.
const LOG_WINDOW: &str = "-40s";

/// A unit of the user's apps that lost processes.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Hit {
    pub unit: String,
    /// systemd-oomd ends every process of a unit; the kernel ends one, such as one page of a browser.
    pub whole: bool,
}

/// The unit of a cgroup path, when it is one of the user's apps.
fn unit_of(cgroup: &str) -> Option<&str> {
    unit_in_slice(cgroup.split_once("/app.slice/")?.1)
}

/// The unit of a path below `app.slice`.
pub fn unit_in_slice(inside: &str) -> Option<&str> {
    inside.split('/').find(|part| matches!(part.rsplit_once('.'), Some((_, "scope" | "service"))))
}

/// `oom_kill` of a `memory.events` file: the processes the kernel killed in a cgroup and those below it.
fn oom_kills(events: &str) -> u64 {
    events.lines().find_map(|l| l.strip_prefix("oom_kill ")).and_then(|n| n.trim().parse().ok()).unwrap_or(0)
}

/// The units of `journalctl -o json` lines, each with the time of its line.
fn logged_units(lines: &str) -> Vec<(u64, String)> {
    let row = |line: &str| {
        let entry: serde_json::Value = serde_json::from_str(line).ok()?;
        let field = |key: &str| entry.get(key).and_then(serde_json::Value::as_str);
        Some((field("__REALTIME_TIMESTAMP")?.parse().ok()?, field("USER_UNIT")?.to_owned()))
    };
    lines.lines().filter_map(row).collect()
}

/// A thread waits in poll(2) on the slice's `memory.events`, so a computer with memory to spare never wakes for this.
fn watch_kernel(app_slice: &Path) -> std::io::Result<mpsc::UnboundedReceiver<()>> {
    let path = app_slice.join("memory.events");
    let mut file = fs::File::open(&path)?;
    let (tx, rx) = mpsc::unbounded_channel();
    std::thread::Builder::new().name("oom-kills".into()).spawn(move || {
        use std::io::{Read as _, Seek as _};
        let mut text = String::new();
        let mut seen = None;
        loop {
            text.clear();
            if file.rewind().and_then(|()| file.read_to_string(&mut text)).is_err() {
                return;
            }
            let kills = oom_kills(&text);
            if seen.replace(kills).is_some_and(|before| kills > before) && tx.send(()).is_err() {
                return;
            }
            let mut fds = [PollFd::new(&file, PollFlags::PRI)];
            if rustix::event::poll(&mut fds, None).is_ok() && fds[0].revents().contains(PollFlags::NVAL) {
                return;
            }
        }
    })?;
    Ok(rx)
}

async fn read_log() -> Vec<(u64, String)> {
    let out = tokio::process::Command::new("journalctl")
        .args(["-q", "-o", "json", "--output-fields=USER_UNIT", "--since", LOG_WINDOW])
        .arg(format!("MESSAGE_ID={KERNEL_KILL_ID}"))
        .output()
        .await;
    match out {
        Ok(out) => logged_units(&String::from_utf8_lossy(&out.stdout)),
        Err(e) => {
            log::warn!("closed: journalctl: {e}");
            Vec::new()
        }
    }
}

/// Sends each unit of the user's apps that systemd-oomd or, with `app_slice`, the kernel hits. The memory guard sends
/// its own (`jobs::end_one`).
pub fn watch(system: Connection, app_slice: Option<PathBuf>, tx: mpsc::UnboundedSender<Hit>) {
    let oomd = tx.clone();
    tokio::spawn(async move {
        use futures_util::StreamExt as _;
        let rule = zbus::MatchRule::builder()
            .msg_type(zbus::message::Type::Signal)
            .sender("org.freedesktop.oom1")
            .interface("org.freedesktop.oom1.Manager")
            .member("Killed")
            .build();
        let Some(rule) = rule.logged("oomd match rule") else { return };
        let Some(mut killed) = zbus::MessageStream::for_match_rule(rule, &system, None).await.logged("oomd signals")
        else {
            return;
        };
        while let Some(Ok(message)) = killed.next().await {
            let Ok((cgroup, _reason)) = message.body().deserialize::<(String, String)>() else { continue };
            if let Some(unit) = unit_of(&cgroup)
                && oomd.send(Hit { unit: unit.to_owned(), whole: true }).is_err()
            {
                return;
            }
        }
    });
    let Some(app_slice) = app_slice else { return };
    tokio::spawn(async move {
        let mut kills = match watch_kernel(&app_slice) {
            Ok(kills) => kills,
            Err(e) => {
                log::warn!("closed: {}: {e}", app_slice.display());
                return;
            }
        };
        let mut told = 0;
        while kills.recv().await.is_some() {
            for wait in LOGGED_AFTER {
                tokio::time::sleep(wait).await;
                let rows = read_log().await;
                let units: BTreeSet<&String> = rows.iter().filter(|(at, _)| *at > told).map(|(_, unit)| unit).collect();
                for unit in units {
                    if tx.send(Hit { unit: unit.clone(), whole: false }).is_err() {
                        return;
                    }
                }
                told = rows.iter().map(|(at, _)| *at).max().unwrap_or(0).max(told);
            }
        }
    });
}

/// What `Compositor1.Apps.App(unit)` answers.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Left {
    /// Empty for a unit that never had a window.
    pub app_id: String,
    pub runs: bool,
    pub windows: u32,
    pub windowless_ms: u32,
}

/// Its last window went this short a time ago: with the kill, not when the user closed an app that stays in the tray.
const WITH_THE_KILL_MS: u32 = 15_000;

impl Left {
    /// The app is gone, not only a part of it. A helper that outlives its app keeps the unit running.
    pub fn closed(&self) -> bool {
        !self.app_id.is_empty() && (!self.runs || (self.windows == 0 && self.windowless_ms < WITH_THE_KILL_MS))
    }
}

/// A closed app as the user knows it.
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct App {
    pub name: String,
    /// Its desktop entry, to open it again; empty when it has none.
    pub entry: String,
    /// The icon its desktop entry names.
    pub icon: String,
}

/// `Name[de]` before `Name`, from the main group of a desktop entry.
fn entry_name(text: &str, languages: &[String]) -> Option<String> {
    let value = |key: &str| {
        main_group(text)
            .find_map(|line| line.strip_prefix(key)?.trim_start().strip_prefix('='))
            .map(|v| v.trim().to_owned())
    };
    languages.iter().find_map(|language| value(&format!("Name[{language}]"))).or_else(|| value("Name"))
}

fn main_group(text: &str) -> impl Iterator<Item = &str> {
    text.lines().skip_while(|l| l.trim() != "[Desktop Entry]").skip(1).take_while(|l| !l.starts_with('['))
}

/// `ne_NP.UTF-8` -> `ne_NP`, `ne`.
pub fn languages(locale: &str) -> Vec<String> {
    let full = locale.split(['.', '@']).next().unwrap_or_default();
    if full.is_empty() || full == "C" || full == "POSIX" {
        return Vec::new();
    }
    let short = full.split('_').next().unwrap_or_default();
    if short == full { vec![full.to_owned()] } else { vec![full.to_owned(), short.to_owned()] }
}

/// The app a window id names: the desktop entry of that name, else one that claims the id (`StartupWMClass`), in the
/// order of `dirs`. Case-blind, as window ids and file names differ in it (org.gnome.Nautilus, gimp and GIMP).
pub fn app(app_id: &str, dirs: &[PathBuf], languages: &[String]) -> App {
    let mut claimed = None;
    for dir in dirs {
        let Ok(entries) = fs::read_dir(dir) else { continue };
        for path in entries.flatten().map(|e| e.path()).filter(|p| p.extension().is_some_and(|e| e == "desktop")) {
            let Some(entry) = path.file_stem().and_then(|s| s.to_str()) else { continue };
            let named = entry.eq_ignore_ascii_case(app_id);
            if !named && claimed.is_some() {
                continue;
            }
            let Ok(text) = fs::read_to_string(&path) else { continue };
            let class = main_group(&text).find_map(|l| l.strip_prefix("StartupWMClass=")).map(str::trim);
            if !named && !class.is_some_and(|c| c.eq_ignore_ascii_case(app_id)) {
                continue;
            }
            let icon = main_group(&text).find_map(|l| l.strip_prefix("Icon=")).map(str::trim);
            let found = App {
                name: entry_name(&text, languages).unwrap_or_else(|| short_name(app_id)),
                entry: entry.to_owned(),
                icon: icon.unwrap_or_default().to_owned(),
            };
            if named {
                return found;
            }
            claimed = Some(found);
        }
    }
    claimed.unwrap_or_else(|| App { name: short_name(app_id), ..App::default() })
}

/// `org.mozilla.firefox` -> `Firefox`.
fn short_name(app_id: &str) -> String {
    let mut chars = app_id.rsplit('.').next().unwrap_or(app_id).chars();
    chars.next().map_or_else(String::new, |first| first.to_uppercase().chain(chars).collect())
}

/// The directories of desktop entries, the user's own first.
pub fn entry_dirs() -> Vec<PathBuf> {
    let home = std::env::var_os("XDG_DATA_HOME")
        .map(PathBuf::from)
        .or_else(|| std::env::var_os("HOME").map(|h| PathBuf::from(h).join(".local/share")));
    let shared = std::env::var("XDG_DATA_DIRS").ok().filter(|d| !d.is_empty());
    let shared = shared.unwrap_or_else(|| "/usr/local/share:/usr/share".to_owned());
    home.into_iter().chain(shared.split(':').map(PathBuf::from)).map(|d| d.join("applications")).collect()
}

/// Title of the notice.
pub fn notice(apps: &[App]) -> String {
    let name = |i: usize| apps.get(i).map_or("", |a| a.name.as_str());
    match apps.len() {
        0 | 1 => format!("{} was closed", name(0)),
        2 => format!("{} and {} were closed", name(0), name(1)),
        n => format!("{}, {} and {} more were closed", name(0), name(1), n - 2),
    }
}

#[cfg(test)]
#[allow(clippy::unwrap_used)]
mod tests {
    use super::*;

    fn left(app_id: &str, runs: bool, windows: u32, windowless_ms: u32) -> Left {
        Left { app_id: app_id.to_owned(), runs, windows, windowless_ms }
    }

    #[test]
    fn only_an_app_that_is_gone_counts_as_closed() {
        assert!(left("firefox", false, 0, 0).closed());
        // The kernel took one page of the browser.
        assert!(!left("firefox", true, 2, 0).closed());
        // Its crash helper outlives it.
        assert!(left("firefox", true, 0, 900).closed());
        // In the tray since an hour: a helper of it was killed.
        assert!(!left("org.telegram.desktop", true, 0, 3_600_000).closed());
        // A job that never had a window: the terminal or the guard speaks for it.
        assert!(!left("", false, 0, 0).closed());
    }

    #[test]
    fn units_come_from_the_apps_slice_only() {
        let manager = "/user.slice/user-1000.slice/user@1000.service";
        assert_eq!(unit_of(&format!("{manager}/app.slice/app-firefox@1.service")), Some("app-firefox@1.service"));
        assert_eq!(
            unit_of(&format!("{manager}/app.slice/app-gnome.slice/app-gnome-x-1.scope")),
            Some("app-gnome-x-1.scope")
        );
        assert_eq!(unit_of(&format!("{manager}/app.slice/app-a.scope/andromeda-guard")), Some("app-a.scope"));
        assert_eq!(unit_of(&format!("{manager}/session.slice/andromeda-shell.service")), None);
        assert_eq!(unit_of("/system.slice/cups.service"), None);
    }

    #[test]
    fn kills_and_log_lines_are_read() {
        assert_eq!(oom_kills("low 0\nhigh 0\nmax 0\noom 3\noom_kill 2\noom_group_kill 0\n"), 2);
        assert_eq!(oom_kills(""), 0);
        let log = "{\"__REALTIME_TIMESTAMP\":\"17\",\"USER_UNIT\":\"app-a.scope\"}\nbroken\n{\"USER_UNIT\":\"x\"}\n";
        assert_eq!(logged_units(log), [(17, "app-a.scope".to_owned())]);
    }

    #[test]
    fn an_app_has_the_name_of_its_desktop_entry() {
        let root = std::env::temp_dir().join(format!("closed-{}", std::process::id()));
        let (own, shared) = (root.join("own"), root.join("shared"));
        fs::create_dir_all(&own).unwrap();
        fs::create_dir_all(&shared).unwrap();
        let entry = |dir: &Path, id: &str, text: &str| {
            fs::write(
                dir.join(format!("{id}.desktop")),
                format!("[Desktop Entry]\n{text}\n[Desktop Action new]\nName=New\n"),
            )
            .unwrap();
        };
        entry(&shared, "firefox_firefox", "Name=Firefox\nName[ne]=फायरफक्स\nIcon=firefox-logo\nStartupWMClass=firefox");
        entry(&shared, "org.gnome.Nautilus", "Name=Files");
        entry(&own, "org.gnome.Nautilus", "Name=My files");
        let dirs = [own, shared];
        let found = |id: &str, locale: &str| app(id, &dirs, &languages(locale));
        let firefox = App { name: "Firefox".into(), entry: "firefox_firefox".into(), icon: "firefox-logo".into() };
        assert_eq!(found("firefox", "en_US.UTF-8"), firefox);
        assert_eq!(found("firefox", "ne_NP.UTF-8").name, "फायरफक्स");
        assert_eq!(found("org.gnome.nautilus", "C").name, "My files");
        assert_eq!(found("com.example.editor", ""), App { name: "Editor".into(), ..App::default() });
        fs::remove_dir_all(&root).unwrap();
    }

    #[test]
    fn the_notice_names_two_apps_and_counts_the_rest() {
        let apps: Vec<App> =
            ["Firefox", "Files", "Time", "Notes"].map(|n| App { name: n.into(), ..App::default() }).into();
        assert_eq!(notice(&apps[..1]), "Firefox was closed");
        assert_eq!(notice(&apps[..2]), "Firefox and Files were closed");
        assert_eq!(notice(&apps), "Firefox, Files and 2 more were closed");
    }
}
