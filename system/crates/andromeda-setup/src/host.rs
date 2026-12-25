//! What apply, undo and recovery touch outside the setup folders and the settings files: the owners, the reader
//! process, systemd, the screens and the clock.

use crate::file::{self, Setup};
use crate::gather::{self, Owners};
use crate::scopes::Scopes;
use crate::{Fail, apps};
use anyhow::{Context, Result};
use serde_json::Value as Json;
use std::collections::HashSet;
use std::io::{self, Read};
use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};
use std::time::{SystemTime, UNIX_EPOCH};

/// How long a change that can lock the user out waits to be kept.
pub const RETURN_AFTER: u64 = 30;
/// The unit of each setup's timer, before its number.
const TIMER: &str = "andromeda-setup-return";
const HELPER: &str = "/usr/lib/andromeda/andromeda-setup";
/// `systemctl` answers this when there is no such unit to stop.
const NOT_LOADED: i32 = 5;
const MAX_ERROR: u64 = 64 << 10;

pub trait Host {
    /// A stranger's setup, read and checked, with the bytes of its files. `stopped`: a folder that a stopped write of
    /// ours left unfinished is read too.
    fn read(&self, path: &Path, stopped: bool) -> Result<Setup>;
    /// Both owners' settings; with `trial`, as they read the setup in that folder.
    fn owners(&self, trial: Option<&Path>) -> Result<Owners>;
    /// This Andromeda, as a setup names it.
    fn version(&self) -> Result<String>;
    /// Undoes setup `number` after `RETURN_AFTER` seconds unless it was kept.
    fn start_return(&self, number: u64) -> Result<()>;
    fn stop_return(&self, number: u64) -> Result<()>;
    /// Each shortcut as the compositor spells it; one that is no chord comes back as it is.
    fn chords(&self, keys: &[String]) -> Result<Vec<String>>;
    /// `/sys/class/drm`.
    fn drm(&self) -> &Path;
    /// The folder the system's own files are below: `/`.
    fn root(&self) -> &Path;
    /// Every package name the sync databases list.
    fn sync_names(&self) -> Result<HashSet<String>>;
    /// What `flatpak` lists from both installations; `None` when there is no such program.
    fn flatpaks(&self) -> Result<Option<String>>;
    fn boot_id(&self) -> Result<String>;
    /// Seconds since the epoch.
    fn now(&self) -> u64;
    fn free_bytes(&self, dir: &Path) -> Result<u64>;
}

#[derive(Debug, Default)]
pub struct System;

/// The error the reader process printed, under its own code and exit code.
fn refusal(printed: &[u8], exit: Option<i32>) -> anyhow::Error {
    let reply: Json = serde_json::from_slice(printed).unwrap_or_default();
    let text = |key: &str| reply["error"][key].as_str().map(str::to_owned);
    let (Some(code), Some(message), Some(hint)) = (text("code"), text("message"), text("hint")) else {
        return Fail::new("unreadable", "The setup file cannot be read.", "Export the setup again.").into();
    };
    let exit = exit.and_then(|code| u8::try_from(code).ok()).unwrap_or(1);
    // One refusal ends the run, so the two strings are kept until then.
    Fail { code: String::leak(code), message, hint: String::leak(hint), exit }.into()
}

impl Host for System {
    fn read(&self, path: &Path, stopped: bool) -> Result<Setup> {
        let scopes = Scopes::load()?;
        let mut child = Command::new(std::env::current_exe().context("the helper's own path")?)
            .arg(if stopped { "read-stopped" } else { "read-in" })
            .arg(path)
            .stdin(Stdio::null())
            .stdout(Stdio::piped())
            .spawn()
            .context("the reader cannot be started")?;
        let mut out = io::BufReader::new(child.stdout.take().context("the reader has no output")?);
        let mut start = Vec::new();
        let magic = file::STREAM.len() as u64;
        (&mut out).take(magic).read_to_end(&mut start)?;
        let read = if start == file::STREAM {
            file::receive(&mut out, &scopes)
        } else {
            (&mut out).take(MAX_ERROR).read_to_end(&mut start)?;
            Err(anyhow::anyhow!("refused"))
        };
        if read.is_err() {
            // It may still be writing what will not be read.
            child.kill()?;
        }
        let status = child.wait()?;
        if start != file::STREAM {
            return Err(refusal(&start, status.code()));
        }
        read
    }

    fn owners(&self, trial: Option<&Path>) -> Result<Owners> {
        gather::owners(gather::OWNER_LIMIT, trial)
    }

    fn version(&self) -> Result<String> {
        gather::version(gather::OWNER_LIMIT)
    }

    fn start_return(&self, number: u64) -> Result<()> {
        let status = Command::new("systemd-run")
            .args(["--user", "--collect", "--quiet"])
            .arg(format!("--unit={TIMER}-{number}"))
            .arg(format!("--on-active={RETURN_AFTER}"))
            .arg("--timer-property=AccuracySec=100ms")
            // Another setup change may hold the lock when the time is up.
            .args(["--property=Restart=on-failure", "--property=RestartSec=1"])
            .args(["--property=StartLimitIntervalSec=600", "--property=StartLimitBurst=60"])
            .args([HELPER, "undo", "--if-not-kept", &number.to_string()])
            .stdin(Stdio::null())
            .stdout(Stdio::null())
            .status()
            .context("systemd-run cannot be started")?;
        anyhow::ensure!(status.success(), "systemd-run failed ({status})");
        Ok(())
    }

    fn chords(&self, keys: &[String]) -> Result<Vec<String>> {
        gather::chords(gather::OWNER_LIMIT, keys)
    }

    fn stop_return(&self, number: u64) -> Result<()> {
        let status = Command::new("systemctl")
            .args(["--user", "--quiet", "stop"])
            .arg(format!("{TIMER}-{number}.timer"))
            .stdin(Stdio::null())
            .stdout(Stdio::null())
            .stderr(Stdio::null())
            .status()
            .context("systemctl cannot be started")?;
        anyhow::ensure!(status.success() || status.code() == Some(NOT_LOADED), "systemctl failed ({status})");
        Ok(())
    }

    fn drm(&self) -> &Path {
        Path::new("/sys/class/drm")
    }

    fn root(&self) -> &Path {
        Path::new("/")
    }

    fn sync_names(&self) -> Result<HashSet<String>> {
        let mut command = Command::new("pacman");
        command.arg("-Slq").env("LC_ALL", "C");
        Ok(gather::output(command, gather::OWNER_LIMIT)?.lines().map(str::to_owned).collect())
    }

    fn flatpaks(&self) -> Result<Option<String>> {
        apps::flatpak_list(Path::new("flatpak"), gather::OWNER_LIMIT)
    }

    fn boot_id(&self) -> Result<String> {
        let id = std::fs::read_to_string("/proc/sys/kernel/random/boot_id").context("the boot id")?;
        Ok(id.trim().to_owned())
    }

    fn now(&self) -> u64 {
        SystemTime::now().duration_since(UNIX_EPOCH).map_or(0, |time| time.as_secs())
    }

    fn free_bytes(&self, dir: &Path) -> Result<u64> {
        let mut dir = PathBuf::from(dir);
        while !dir.exists() && dir.pop() {}
        let stat = rustix::fs::statvfs(&dir).with_context(|| format!("free space of {}", dir.display()))?;
        Ok(stat.f_bavail.saturating_mul(stat.f_frsize))
    }
}
