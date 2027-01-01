//! Repository updates without root and without touching the real database: sync a copy of it, as `checkupdates`
//! (pacman-contrib) does, so a check can never cause a partial upgrade.

use std::collections::HashMap;
use std::path::Path;

use anyhow::{Context, Result, bail};
use tokio::process::Command;

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Update {
    pub name: String,
    pub old: String,
    pub new: String,
    pub size: u64,
    /// From the Andromeda repository.
    pub ours: bool,
}

/// `pacman -Qu` lines: `name old -> new`, optionally followed by ` [ignored]` (`IgnorePkg`: held, not upgraded).
/// Returns (upgrades, held).
pub fn parse_upgrades(text: &str) -> (Vec<Update>, Vec<Update>) {
    let (mut updates, mut held) = (Vec::new(), Vec::new());
    for line in text.lines() {
        let mut parts = line.split_whitespace();
        let (Some(name), Some(old), Some("->"), Some(new)) = (parts.next(), parts.next(), parts.next(), parts.next())
        else {
            continue;
        };
        let update = Update { name: name.into(), old: old.into(), new: new.into(), size: 0, ours: false };
        match parts.next() {
            None => updates.push(update),
            Some("[ignored]") => held.push(update),
            Some(_) => {}
        }
    }
    (updates, held)
}

/// `pacman -Sup --print-format '%n %s %r'` lines: name, download size in bytes and repository.
pub fn parse_sizes(text: &str) -> HashMap<String, (u64, String)> {
    text.lines()
        .filter_map(|line| {
            let mut parts = line.split_whitespace();
            let (name, size) = (parts.next()?, parts.next()?.parse().ok()?);
            Some((name.to_owned(), (size, parts.next().unwrap_or_default().to_owned())))
        })
        .collect()
}

/// The installed packages (one directory each) and the system's sync databases.
pub const WATCH: &[crate::db_watch::Watch] = &[
    crate::db_watch::Watch { dir: "/var/lib/pacman/local", names: &[], suffix: "" },
    crate::db_watch::Watch { dir: "/var/lib/pacman/sync", names: &[], suffix: ".db" },
];

pub fn history() -> std::io::Result<Vec<andromeda_update::history::Entry>> {
    Ok(andromeda_update::history::pacman(&andromeda_update::history::tail(Path::new("/var/log/pacman.log"))?))
}

/// Lists upgrades with `checkupdates` (pacman-contrib), which syncs a private copy of the databases in `db`.
pub async fn check(db: &Path) -> Result<(Vec<Update>, Vec<Update>)> {
    tokio::fs::create_dir_all(db).await?;
    let out = Command::new("checkupdates")
        .arg("--nocolor")
        .env("CHECKUPDATES_DB", db)
        .env("LC_ALL", "C")
        .envs(andromeda_rt::proxy::own_variables())
        .output()
        .await
        .context("checkupdates (pacman-contrib)")?;
    // 0: updates, 2: none, anything else: failure.
    match out.status.code() {
        Some(2) => return Ok((Vec::new(), Vec::new())),
        Some(0) => {}
        _ => bail!("checkupdates: {}", String::from_utf8_lossy(&out.stderr).trim()),
    }
    let (mut updates, held) = parse_upgrades(&String::from_utf8_lossy(&out.stdout));
    describe(db, &mut updates).await?;
    Ok((updates, held))
}

pub async fn waiting_for_stable(db: &Path) -> Result<bool> {
    let out = Command::new("pacman")
        .args(["-Sl", "--dbpath"])
        .arg(db)
        .arg(andromeda_update::repo::PACMAN_REPO)
        .env("LC_ALL", "C")
        .output()
        .await
        .context("pacman -Sl")?;
    if !out.status.success() {
        bail!("pacman -Sl: {}", String::from_utf8_lossy(&out.stderr).trim());
    }
    for line in String::from_utf8_lossy(&out.stdout).lines() {
        let Some((package, installed)) = line.split_once(" [installed: ") else { continue };
        let Some(available) = package.split_ascii_whitespace().nth(2) else { continue };
        let version = Command::new("vercmp").args([installed.trim_end_matches(']'), available]).output().await?;
        anyhow::ensure!(version.status.success(), "vercmp failed for {package}");
        if std::str::from_utf8(&version.stdout)?.trim().parse::<i32>()? > 0 {
            return Ok(true);
        }
    }
    Ok(false)
}

/// What is left of the last check's list after packages changed, from its databases in `db`; nothing is downloaded.
pub async fn relist(db: &Path) -> Result<(Vec<Update>, Vec<Update>)> {
    relist_with("pacman", db).await
}

async fn relist_with(pacman: &str, db: &Path) -> Result<(Vec<Update>, Vec<Update>)> {
    let out = Command::new(pacman)
        .args(["-Qu", "--dbpath"])
        .arg(db)
        .env("LC_ALL", "C")
        .output()
        .await
        .context("pacman -Qu")?;
    // It also ends with 1 when nothing is left.
    let nothing = out.status.code() == Some(1) && out.stderr.is_empty();
    if !out.status.success() && !nothing {
        bail!("pacman -Qu: {}", String::from_utf8_lossy(&out.stderr).trim());
    }
    let (mut updates, held) = parse_upgrades(&String::from_utf8_lossy(&out.stdout));
    describe(db, &mut updates).await?;
    Ok((updates, held))
}

/// Adds the download sizes and which updates are from the Andromeda repository.
async fn describe(db: &Path, updates: &mut [Update]) -> Result<()> {
    if updates.is_empty() {
        return Ok(());
    }
    let sizes = Command::new("pacman")
        .args(["-Sup", "--print-format", "%n %s %r", "--dbpath"])
        .arg(db)
        .env("LC_ALL", "C")
        .output()
        .await
        .context("pacman -Sup")?;
    if sizes.status.success() {
        let sizes = parse_sizes(&String::from_utf8_lossy(&sizes.stdout));
        for update in updates {
            if let Some((size, repo)) = sizes.get(&update.name) {
                update.size = *size;
                update.ours = repo == andromeda_update::repo::PACMAN_REPO;
            }
        }
    }
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;

    /// A script in the place of pacman.
    fn stand_in(dir: &Path, name: &str, body: &str) -> String {
        std::fs::create_dir_all(dir).unwrap();
        let file = dir.join(name);
        let text = dir.join(format!("{name}.sh"));
        std::fs::write(&text, format!("#!/bin/sh\n{body}\n")).unwrap();
        // Another process makes the program: a child that another test starts could hold a file written here open for
        // writing, and then it does not start.
        let made = std::process::Command::new("install").args(["-m", "755"]).args([&text, &file]).status().unwrap();
        assert!(made.success());
        file.display().to_string()
    }

    #[tokio::test]
    async fn a_list_without_updates_is_no_failure_and_a_missing_database_is() {
        let dir = std::env::temp_dir().join(format!("andromeda-relist-{}", std::process::id()));
        let pacman = |name: &str, body: &str| stand_in(&dir, name, body);
        let done = relist_with(&pacman("done", "exit 1"), &dir).await.unwrap();
        assert!(done.0.is_empty() && done.1.is_empty());
        let left = relist_with(&pacman("left", "echo 'mesa 1-1 -> 2-1 [ignored]'"), &dir).await.unwrap();
        assert_eq!((left.0.len(), left.1.len()), (0, 1));
        assert!(relist_with(&pacman("gone", "echo 'no database' >&2; exit 1"), &dir).await.is_err());
        tokio::fs::remove_dir_all(&dir).await.unwrap();
    }

    #[test]
    fn ignored_packages_are_held_and_noise_is_skipped() {
        let text = "linux 6.9.1-1 -> 6.9.2-1\nmesa 1:24.1-1 -> 1:24.2-1 [ignored]\nwarning: something\n";
        let (updates, held) = parse_upgrades(text);
        assert_eq!(updates.len(), 1);
        assert_eq!((updates[0].name.as_str(), updates[0].new.as_str()), ("linux", "6.9.2-1"));
        assert_eq!((held.len(), held[0].name.as_str()), (1, "mesa"));
    }

    #[test]
    fn sizes_by_name() {
        let sizes = parse_sizes("linux 140123456 core\nbroken line\nmesa 0 extra\n");
        assert_eq!(sizes.get("linux"), Some(&(140_123_456, "core".to_owned())));
        assert_eq!(sizes.get("mesa").map(|s| s.0), Some(0));
        assert_eq!(sizes.len(), 2);
    }
}
