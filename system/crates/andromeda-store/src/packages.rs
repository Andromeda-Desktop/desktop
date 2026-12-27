//! Apps from the distribution's own packages (pacman or apt), as a second place for an app of the catalogue. Reading needs
//! no rights. Installing and removing asks andromeda-update-helper, which asks for the password.

use std::collections::HashMap;
use std::path::PathBuf;
use std::process::Command;
use std::sync::Arc;
use std::time::{Duration, SystemTime};

use andromeda_packages::Index;
use anyhow::{Context, Result, bail};
use futures_util::StreamExt;
use libflatpak::gio::Cancellable;
use libflatpak::gio::prelude::CancellableExt;
use zbus::Connection;

use crate::app_files::Seen;
use crate::flatpak::Failure;
use crate::queue::State;

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Manager {
    Pacman,
    Apt,
}

/// The distribution this computer runs, when its packages can be used.
#[derive(Clone, Debug)]
pub struct Distribution {
    pub manager: Manager,
    /// As it calls itself: "Arch Linux", "Ubuntu".
    pub name: String,
}

/// What an install from the packages would bring.
#[derive(Debug, Default, PartialEq, Eq)]
pub struct Offer {
    pub version: String,
    /// With everything the app needs that is not here yet.
    pub download: u64,
    /// Bytes of the app alone on disk.
    pub installed: u64,
}

/// (version, bytes on disk) by package.
pub type Here = HashMap<String, (String, u64)>;

/// Which package holds which app, read again when the distribution's files changed.
#[derive(Default)]
pub struct Shelf {
    written: Option<SystemTime>,
    index: Arc<Index>,
}

impl Shelf {
    /// Blocking, a moment after the files changed.
    pub fn index(&mut self) -> Arc<Index> {
        let (files, written) = match std::env::var_os("ANDROMEDA_STORE_PACKAGES") {
            // Only for tests.
            Some(file) => (vec![PathBuf::from(file)], Some(SystemTime::UNIX_EPOCH)),
            None => andromeda_packages::files(),
        };
        if written != self.written || self.index.is_empty() {
            self.index = Arc::new(Index::new(&andromeda_packages::load(&files)));
            self.written = written;
        }
        self.index.clone()
    }
}

pub fn distribution() -> Option<Distribution> {
    let file = std::env::var_os("ANDROMEDA_STORE_OS").map_or_else(|| "/etc/os-release".into(), PathBuf::from);
    parse_os(&std::fs::read_to_string(file).ok()?)
}

fn parse_os(text: &str) -> Option<Distribution> {
    let value = |key: &str| {
        let line = text.lines().find_map(|line| line.strip_prefix(key)?.strip_prefix('='))?;
        Some(line.trim().trim_matches(['"', '\'']).to_owned())
    };
    let ids = format!("{} {}", value("ID").unwrap_or_default(), value("ID_LIKE").unwrap_or_default());
    let is = |name: &str| ids.split_whitespace().any(|id| id == name);
    let manager = if is("arch") {
        Manager::Pacman
    } else if is("debian") || is("ubuntu") {
        Manager::Apt
    } else {
        return None;
    };
    Some(Distribution { manager, name: value("NAME").unwrap_or_default() })
}

fn output(program: &str, args: &[&str]) -> Result<String> {
    let out = Command::new(program).args(args).env("LC_ALL", "C").output().with_context(|| program.to_owned())?;
    if !out.status.success() {
        bail!("{program} {}: {}", args.join(" "), String::from_utf8_lossy(&out.stderr).trim());
    }
    Ok(String::from_utf8_lossy(&out.stdout).into_owned())
}

/// Blocking. `package` is a name from the index, so never an option.
pub fn offer(manager: Manager, package: &str) -> Result<Offer> {
    match manager {
        Manager::Pacman => {
            let about = output("pacman", &["-Si", package])?;
            let plan = output("pacman", &["-S", "--print", "--noconfirm", "--print-format", "%n %s", package])?;
            Ok(Offer {
                version: field(&about, "Version").unwrap_or_default().to_owned(),
                download: plan.lines().filter_map(|l| l.split_once(' ')?.1.trim().parse::<u64>().ok()).sum(),
                installed: field(&about, "Installed Size").map_or(0, pacman_size),
            })
        }
        Manager::Apt => {
            let about = output("apt-cache", &["show", "--no-all-versions", package])?;
            let plan = output("apt-get", &["-qq", "-y", "--print-uris", "install", package])?;
            Ok(Offer {
                version: field(&about, "Version").unwrap_or_default().to_owned(),
                download: plan
                    .lines()
                    .filter(|l| l.starts_with('\''))
                    .filter_map(|l| l.split_whitespace().nth(2)?.parse::<u64>().ok())
                    .sum(),
                installed: field(&about, "Installed-Size").and_then(|kb| kb.parse::<u64>().ok()).unwrap_or(0) * 1024,
            })
        }
    }
}

/// "Key   : value" of pacman and "Key: value" of apt.
fn field<'a>(text: &'a str, key: &str) -> Option<&'a str> {
    text.lines().find_map(|line| Some(line.strip_prefix(key)?.trim_start().strip_prefix(':')?.trim()))
}

/// "120.50 MiB" in bytes.
fn pacman_size(text: &str) -> u64 {
    let (number, unit) = text.split_once(' ').unwrap_or((text, "B"));
    let scale = match unit.trim() {
        "KiB" => 1024.0,
        "MiB" => 1024.0 * 1024.0,
        "GiB" => 1024.0 * 1024.0 * 1024.0,
        _ => 1.0,
    };
    // Far below 2^53, and never negative.
    #[allow(clippy::cast_possible_truncation, clippy::cast_sign_loss)]
    let bytes = (number.parse::<f64>().unwrap_or(0.0).max(0.0) * scale).round() as u64;
    bytes
}

/// Which of `packages` are here. Blocking.
pub fn here(manager: Manager, packages: &[&str]) -> Result<Here> {
    let mut found = Here::new();
    match manager {
        Manager::Pacman => {
            let all = output("pacman", &["-Q"])?;
            let names: Vec<&str> = all.lines().filter_map(|l| Some(l.split_once(' ')?.0)).collect();
            let wanted: Vec<&str> = packages.iter().copied().filter(|p| names.contains(p)).collect();
            if wanted.is_empty() {
                return Ok(found);
            }
            let about = output("pacman", &[&["-Qi"][..], &wanted].concat())?;
            for part in about.split("\n\n") {
                if let Some(name) = field(part, "Name") {
                    let version = field(part, "Version").unwrap_or_default().to_owned();
                    found.insert(name.to_owned(), (version, field(part, "Installed Size").map_or(0, pacman_size)));
                }
            }
        }
        Manager::Apt => {
            let format = "-f=${db:Status-Status} ${Package} ${Version} ${Installed-Size}\n";
            for line in output("dpkg-query", &["-W", format])?.lines() {
                let mut parts = line.split(' ');
                if let (Some("installed"), Some(name), Some(version)) = (parts.next(), parts.next(), parts.next())
                    && packages.contains(&name)
                {
                    let size = parts.next().and_then(|kb| kb.parse::<u64>().ok()).unwrap_or(0) * 1024;
                    found.insert(name.to_owned(), (version.to_owned(), size));
                }
            }
        }
    }
    Ok(found)
}

#[zbus::proxy(
    interface = "org.andromeda.UpdateHelper1.Apps",
    default_service = "org.andromeda.UpdateHelper1",
    default_path = "/org/andromeda/UpdateHelper1/Apps"
)]
trait Helper {
    fn install(&self, id: &str) -> zbus::Result<()>;
    fn remove(&self, id: &str) -> zbus::Result<()>;
    fn install_file(&self, file: zbus::Fd<'_>, sha256: &str, accepted: &[String]) -> zbus::Result<()>;
    fn cancel_file(&self) -> zbus::Result<()>;
    fn remove_file(&self, package: &str) -> zbus::Result<()>;
    #[zbus(signal)]
    fn progress(&self, id: &str, done: u64, total: u64) -> zbus::Result<()>;
}

/// Installs or removes the app through the helper, which asks for the password. `progress` gets bytes.
pub async fn change(id: &str, install: bool, progress: impl Fn(u64, u64)) -> State {
    let work = async {
        let conn = Connection::system().await?;
        let helper = HelperProxy::new(&conn).await?;
        let mut steps = helper.receive_progress().await?;
        let call = async { if install { helper.install(id).await } else { helper.remove(id).await } };
        tokio::pin!(call);
        loop {
            tokio::select! {
                answer = &mut call => break answer,
                Some(step) = steps.next() => {
                    if let Ok(step) = step.args() && step.id == id {
                        progress(step.done, step.total);
                    }
                }
            }
        }
    };
    finish(id, work.await)
}

const REASONS: [&str; 15] = [
    "network",
    "timeout",
    "space",
    "signature",
    "gone",
    "busy",
    "update-first",
    "needed",
    "conflict",
    "changed",
    "script",
    "half",
    "broken",
    "distribution",
    "architecture",
];

/// How often a running install looks whether the person cancelled it.
const LOOK: Duration = Duration::from_millis(100);

/// Installs the Debian package that the person looked at, through the helper, which asks for the password. Cancelled, or
/// when it fails, everything is as before.
pub async fn install_file(
    seen: &Seen,
    accepted: &[String],
    cancel: &Cancellable,
    progress: impl Fn(u64, u64),
) -> State {
    let work = async {
        let file = seen.open().map_err(|e| zbus::Error::from(zbus::fdo::Error::Failed(format!("changed: {e:#}"))))?;
        let conn = Connection::system().await?;
        let helper = HelperProxy::new(&conn).await?;
        let mut steps = helper.receive_progress().await?;
        let call = helper.install_file(zbus::Fd::from(&file), &seen.sha256, accepted);
        tokio::pin!(call);
        let (mut look, mut told) = (tokio::time::interval(LOOK), false);
        loop {
            tokio::select! {
                answer = &mut call => break answer,
                Some(step) = steps.next() => {
                    if let Ok(step) = step.args() && step.id == "file" {
                        progress(step.done, step.total);
                    }
                }
                _ = look.tick() => {
                    if cancel.is_cancelled() && !told {
                        told = true;
                        helper.cancel_file().await?;
                    }
                }
            }
        }
    };
    finish(&seen.look.package, work.await)
}

/// Removes a package that came with `install_file`, and what came with it.
pub async fn remove_file(package: &str) -> State {
    let work = async { HelperProxy::new(&Connection::system().await?).await?.remove_file(package).await };
    finish(package, work.await)
}

fn finish(package: &str, answer: zbus::Result<()>) -> State {
    match answer {
        Ok(()) => State::Done,
        Err(e) => {
            log::warn!("{package}: {e}");
            ended(&e)
        }
    }
}

/// What the helper's error means for the job.
fn ended(e: &zbus::Error) -> State {
    let message = match e {
        zbus::Error::MethodError(name, _, _) if *name == "org.freedesktop.PolicyKit1.Error.Cancelled" => {
            return State::Cancelled;
        }
        zbus::Error::FDO(e) => match e.as_ref() {
            zbus::fdo::Error::AccessDenied(message) => return State::Failed("denied", message.clone()),
            zbus::fdo::Error::Failed(message) => message.clone(),
            other => other.to_string(),
        },
        other => other.to_string(),
    };
    let word = message.split_once(": ").map_or("", |(word, _)| word);
    if word == "cancelled" {
        return State::Cancelled;
    }
    let reason = REASONS.iter().find(|r| **r == word).copied().unwrap_or("other");
    State::Failed(reason, message)
}

/// The package of an app, or why there is none.
pub fn package(index: &Index, id: &str) -> Result<String> {
    let found = index.package(id).map(ToOwned::to_owned);
    found.ok_or_else(|| Failure::error("gone", format!("the distribution has no {id}")))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn the_distribution_tells_its_package_manager() {
        let arch = parse_os("NAME=\"CachyOS Linux\"\nID=cachyos\nID_LIKE=arch\n").unwrap();
        assert_eq!((arch.manager, arch.name.as_str()), (Manager::Pacman, "CachyOS Linux"));
        let ubuntu =
            parse_os("PRETTY_NAME=\"Ubuntu 26.04 LTS\"\nNAME=\"Ubuntu\"\nID=ubuntu\nID_LIKE=debian\n").unwrap();
        assert_eq!((ubuntu.manager, ubuntu.name.as_str()), (Manager::Apt, "Ubuntu"));
        assert!(parse_os("NAME=Fedora\nID=fedora\n").is_none());
    }

    #[test]
    fn what_the_tools_print() {
        let pacman = "Repository      : extra\nName            : gimp\nVersion         : 3.2.2-1\nInstalled Size  : 131.45 MiB\n";
        assert_eq!(field(pacman, "Version"), Some("3.2.2-1"));
        assert_eq!(field(pacman, "Installed Size").map(pacman_size), Some(137_835_315));
        assert_eq!(field("Package: gimp\nInstalled-Size: 32954\n", "Installed-Size"), Some("32954"));
        assert_eq!((pacman_size("12 B"), pacman_size("x")), (12, 0));
    }
}
