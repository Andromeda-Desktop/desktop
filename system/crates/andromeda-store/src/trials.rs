//! Apps that somebody tries for a day: which ones they are, when each one goes, and the notice an hour before. An app
//! only goes after that notice was on screen for an hour with the computer on, and never while it is open.

use std::collections::HashMap;
use std::path::{Path, PathBuf};
use std::time::{Duration, Instant};
use std::{env, fs};

use anyhow::{Context, Result};
use libflatpak::Instance;
use libflatpak::glib::{KeyFile, KeyFileFlags};
use libflatpak::prelude::InstanceExt;
use zbus::Connection;

use andromeda_rt::logged::Logged;
use andromeda_rt::notify::{self, Notice};

use crate::updates;

/// Starts the daemon every hour while there is a trial; it looks for the file itself when a session begins.
const TIMER: &str = "andromeda-store-trials.timer";
/// The key of the notice's button.
pub const KEEP: &str = "keep";

/// How long a trial lasts, and how long before its end the notice comes.
#[derive(Clone, Copy, Debug)]
pub struct Terms {
    pub day: Duration,
    pub notice: Duration,
}

impl Terms {
    /// A test shortens them: "seconds of the day,seconds of the notice".
    pub fn get() -> Self {
        let short = env::var("ANDROMEDA_STORE_TRIAL").ok();
        let short = short.as_deref().and_then(|s| s.split_once(','));
        let seconds = short.and_then(|(day, notice)| Some((day.parse().ok()?, notice.parse().ok()?)));
        let (day, notice) = seconds.unwrap_or((24 * 3600, 3600));
        Self { day: Duration::from_secs(day), notice: Duration::from_secs(notice) }
    }

    /// How often the daemon looks at the trials while it runs.
    pub fn look(self) -> Duration {
        (self.notice / 60).max(Duration::from_millis(200))
    }
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Trial {
    pub id: String,
    /// When its day is over, in unix seconds.
    pub ends: i64,
    /// The app had no files of its own before, so what is there now came with the trial and goes with it.
    pub fresh: bool,
}

/// The trials on disk. Without any there is no file, and the timer rests.
pub struct Trials {
    file: PathBuf,
    notes: KeyFile,
}

impl Trials {
    pub fn file() -> Result<PathBuf> {
        Ok(updates::Notes::file()?.with_file_name("trials"))
    }

    pub fn open(file: &Path) -> Self {
        let notes = KeyFile::new();
        if file.exists()
            && let Err(e) = notes.load_from_file(file, KeyFileFlags::NONE)
        {
            log::warn!("{}: {e}; starting anew", file.display());
        }
        Self { file: file.to_owned(), notes }
    }

    pub fn all(&self) -> Vec<Trial> {
        let trial = |id: &str| {
            let ends = self.notes.int64(id, "ends").ok()?;
            Some(Trial { id: id.to_owned(), ends, fresh: self.notes.boolean(id, "fresh").unwrap_or(false) })
        };
        self.notes.groups().iter().filter_map(|id| trial(id.as_str())).collect()
    }

    pub fn begin(&self, trial: &Trial) -> Result<()> {
        self.notes.set_int64(&trial.id, "ends", trial.ends);
        self.notes.set_boolean(&trial.id, "fresh", trial.fresh);
        self.save()
    }

    /// The app stays for good, or it is gone. False when nobody was trying it.
    pub fn end(&self, id: &str) -> Result<bool> {
        if self.notes.remove_group(id).is_err() {
            return Ok(false);
        }
        self.save().map(|()| true)
    }

    fn save(&self) -> Result<()> {
        let dir = self.file.parent().context("no folder")?;
        let shown = || self.file.display().to_string();
        if self.notes.groups().is_empty() {
            return fs::remove_file(&self.file).with_context(shown);
        }
        fs::create_dir_all(dir).with_context(shown)?;
        let mut new = tempfile::NamedTempFile::new_in(dir)?;
        std::io::Write::write_all(&mut new, self.notes.to_data().as_bytes())?;
        new.persist(&self.file).with_context(shown)?;
        Ok(())
    }
}

/// The notice about one app. It is forgotten with the daemon, so after a restart the hour begins again.
#[derive(Clone, Copy, Debug)]
pub struct Told {
    /// The clock of `Instant` rests while the computer sleeps.
    pub at: Instant,
    pub notice: u32,
}

#[derive(Debug, PartialEq, Eq)]
pub enum Step {
    Wait,
    Tell,
    /// The day is over and the notice was up long enough.
    End,
}

pub fn step(trial: &Trial, told: Option<&Told>, terms: Terms, now: i64) -> Step {
    let notice = i64::try_from(terms.notice.as_secs()).unwrap_or(i64::MAX);
    match told {
        None if now >= trial.ends.saturating_sub(notice) => Step::Tell,
        Some(told) if now >= trial.ends && told.at.elapsed() >= terms.notice => Step::End,
        _ => Step::Wait,
    }
}

/// Blocking.
pub fn open_apps() -> Vec<String> {
    Instance::all().iter().filter(|i| i.is_running()).filter_map(|i| i.app().map(Into::into)).collect()
}

/// Shows the notice that `name` goes soon, and returns its number.
pub async fn tell(conn: &Connection, trial: &Trial, name: &str, icon: &str) -> zbus::Result<u32> {
    let summary = format!("{name} goes in an hour");
    let body = if trial.fresh {
        "You tried it for a day. Its settings go with it, and files you saved in your folders stay."
    } else {
        "You tried it for a day. The settings it had before stay."
    };
    let hints = HashMap::from([("urgency", 2_u8.into())]);
    let actions = [KEEP, "Keep it"];
    let icon = if icon.is_empty() { &trial.id } else { icon };
    notify::notify(
        conn,
        &Notice { app: "App Store", replaces: 0, icon, summary: &summary, body, actions: &actions, hints },
    )
    .await
}

/// Has systemd start the daemon every hour, or no more. Without systemd the trials end when the store is next used.
pub async fn arm(conn: &Connection, on: bool) {
    const SYSTEMD: &str = "org.freedesktop.systemd1";
    let method = if on { "StartUnit" } else { "StopUnit" };
    conn.call_method(
        Some(SYSTEMD),
        "/org/freedesktop/systemd1",
        Some("org.freedesktop.systemd1.Manager"),
        method,
        &(TIMER, "replace"),
    )
    .await
    .logged("the timer of the trials");
}

#[cfg(test)]
mod tests {
    use super::*;

    const DAY: i64 = 24 * 3600;
    const TERMS: Terms = Terms { day: Duration::from_secs(24 * 3600), notice: Duration::from_secs(3600) };

    fn trial(id: &str, fresh: bool) -> Trial {
        Trial { id: id.to_owned(), ends: DAY, fresh }
    }

    #[test]
    fn an_app_goes_an_hour_after_the_notice_and_not_before_its_day_is_over() {
        let app = trial("org.a.A", true);
        assert_eq!(step(&app, None, TERMS, DAY - 3601), Step::Wait);
        assert_eq!(step(&app, None, TERMS, DAY - 3600), Step::Tell);
        assert_eq!(step(&app, None, TERMS, DAY * 9), Step::Tell, "the computer was off: the notice comes first");
        let told = |ago| Told { at: Instant::now().checked_sub(Duration::from_secs(ago)).unwrap(), notice: 1 };
        assert_eq!(step(&app, Some(&told(60)), TERMS, DAY * 9), Step::Wait);
        assert_eq!(step(&app, Some(&told(3600)), TERMS, DAY - 1), Step::Wait);
        assert_eq!(step(&app, Some(&told(3600)), TERMS, DAY), Step::End);
    }

    #[test]
    fn the_file_is_there_only_while_somebody_tries_something() -> Result<()> {
        let dir = tempfile::tempdir()?;
        let file = dir.path().join("store/trials");
        assert!(Trials::open(&file).all().is_empty() && !Trials::open(&file).end("org.a.A")?);
        Trials::open(&file).begin(&trial("org.a.A", true))?;
        Trials::open(&file).begin(&trial("org.b.B", false))?;
        assert_eq!(Trials::open(&file).all(), [trial("org.a.A", true), trial("org.b.B", false)]);
        assert!(Trials::open(&file).end("org.a.A")?);
        assert_eq!(Trials::open(&file).all(), [trial("org.b.B", false)]);
        assert!(Trials::open(&file).end("org.b.B")? && !file.exists());
        Ok(())
    }
}
