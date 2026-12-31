//! The system upgrade on apt, the equal of transaction.rs on libalpm: a package removal is a question that stops the
//! transaction, so the page shows it instead of apt taking it (docs/system.md §1). Conffile prompts keep the local
//! file. Progress comes from `APT::Status-Fd`. Pending snap refreshes run after apt, in the same authorized run.
//! Blocking: runs on its own thread.

use std::io::{BufRead, BufReader};
use std::process::{Command, Output, Stdio};

use anyhow::{Context, Result, bail};

use andromeda_packages::apt::uri_bytes;
use andromeda_rt::proxy::Relay;

use crate::apps::{Report, Stop};
use crate::guard::Journal;

pub enum Event {
    /// (stage, percent 0-100, package)
    Progress(String, i32, String),
}

/// What an upgrade covers.
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum Scope {
    /// The full system upgrade.
    All,
    /// Only the packages of the Andromeda apt source; refused when they need a newer system package.
    Andromeda,
}

/// Adding packages to the upgrade is built on libalpm only.
pub const INSTALLS: bool = false;

/// The message start the page shows as "update the system first".
pub const NEEDS_SYSTEM: &str = "needs a system update first";

/// One package from a file, its undoing and its removal.
#[path = "transaction_apt_file.rs"]
pub mod file;

const LISTS: &str = "/var/lib/apt/lists";

pub struct Outcome {
    /// Packages the transaction installs or upgrades ("name version"), then those it removes ("-name").
    pub targets: Vec<String>,
    /// Removals apt wants; with `committed` false, the ones that stopped the run.
    pub questions: Vec<String>,
    pub committed: bool,
}

pub(super) fn apt_get() -> Command {
    apt_get_at("apt-get")
}

/// The variables of the person's proxy relay on a command that downloads; apt's own `Acquire::http::Proxy` still wins.
/// Refused unless the person's relay is who listens. The command connects later: a port that is freed and taken by
/// another user in between is not seen.
pub(super) fn through<'a>(command: &'a mut Command, relay: Option<&Relay>) -> Result<&'a mut Command> {
    if let Some(relay) = relay {
        relay.listening().context("the proxy relay").map_err(|e| why(&e))?;
    }
    Ok(command.envs(relay.map(Relay::variables).unwrap_or_default()))
}

pub fn package_lock() -> Result<Vec<std::fs::File>> {
    use std::path::Path;

    let out = Command::new("apt-config")
        .args([
            "shell",
            "status",
            "Dir::State::status/f",
            "lists",
            "Dir::State::lists/d",
            "archives",
            "Dir::Cache::archives/d",
        ])
        .output()
        .context("apt-config shell")?;
    anyhow::ensure!(out.status.success(), "apt-config shell: {}", String::from_utf8_lossy(&out.stderr));
    let config = std::str::from_utf8(&out.stdout)?;
    let get = |key: &str| -> Result<&Path> {
        let dir = config
            .lines()
            .find_map(|line| line.strip_prefix(key)?.strip_prefix("='")?.trim_end_matches(';').strip_suffix('\''))
            .context("apt-config lock path")?;
        let path = Path::new(dir);
        anyhow::ensure!(path.is_absolute() && !dir.contains('\''), "invalid apt lock path");
        Ok(path)
    };
    let dpkg = get("status")?.parent().context("dpkg status directory")?;
    [dpkg.join("lock-frontend"), dpkg.join("lock"), get("lists")?.join("lock"), get("archives")?.join("lock")]
        .iter()
        .map(|path| apt_lock(path))
        .collect()
}

fn apt_lock(path: &std::path::Path) -> Result<std::fs::File> {
    use rustix::fs::{FlockOperation, Mode, OFlags, fcntl_lock, open};

    let file = std::fs::File::from(open(
        path,
        OFlags::RDWR | OFlags::CREATE | OFlags::NOFOLLOW | OFlags::CLOEXEC,
        Mode::RUSR | Mode::WUSR | Mode::RGRP | Mode::ROTH,
    )?);
    fcntl_lock(&file, FlockOperation::NonBlockingLockExclusive)
        .with_context(|| format!("unable to lock database ({})", path.display()))?;
    Ok(file)
}

fn apt_get_at(program: &str) -> Command {
    let mut cmd = Command::new(program);
    cmd.env("LC_ALL", "C").env("DEBIAN_FRONTEND", "noninteractive");
    // unattended-upgrades stays on (Ubuntu's daily security default); wait for its dpkg lock instead of failing.
    cmd.args(["-o", "DPkg::Lock::Timeout=600"]);
    cmd
}

/// `apt-get -s` lines: `Inst name [old] (new ...)` and `Remv name [old]`.
fn plan(text: &str) -> (Vec<String>, Vec<String>) {
    let mut targets = Vec::new();
    let mut removed = Vec::new();
    for line in text.lines() {
        let mut parts = line.split_whitespace();
        match (parts.next(), parts.next()) {
            (Some("Inst"), Some(name)) => {
                let new = parts.find_map(|p| p.strip_prefix('(')).unwrap_or_default();
                targets.push(format!("{name} {new}"));
            }
            (Some("Remv" | "Purg"), Some(name)) => removed.push(name.to_owned()),
            _ => {}
        }
    }
    (targets, removed)
}

/// `pmstatus:pkg:percent:text` and `dlstatus:pkg:percent:text` lines on the status fd.
fn status(line: &str) -> Option<Event> {
    let mut parts = line.splitn(4, ':');
    let stage = match parts.next()? {
        "dlstatus" => "download",
        "pmstatus" => "install",
        _ => return None,
    };
    let package = parts.next()?.to_owned();
    let percent: i32 = parts.next()?.split('.').next()?.parse().ok()?;
    Some(Event::Progress(stage.to_owned(), percent.clamp(0, 100), package))
}

/// `dry_run`: plans against the lists as they are (no refresh) and lists the targets. Otherwise refreshes, plans and
/// commits. `before_commit` runs once the commit is certain (the snapshot); its error stops the upgrade.
pub fn upgrade(
    scope: Scope,
    add: &[String],
    dry_run: bool,
    accepted: &[String],
    relay: Option<&Relay>,
    events: &tokio::sync::mpsc::UnboundedSender<Event>,
    before_commit: &mut dyn FnMut(&[String]) -> Result<Journal>,
) -> Result<Outcome> {
    if !add.is_empty() {
        bail!("installing apps is not supported with apt");
    }
    if scope == Scope::Andromeda {
        return upgrade_andromeda(dry_run, accepted, relay, events, before_commit);
    }
    if !dry_run {
        let out = through(&mut apt_get(), relay)?.args(["-qq", "update"]).output().context("apt-get update")?;
        let said = String::from_utf8_lossy(&out.stderr);
        if !out.status.success() {
            bail!("apt-get update: {}", said.trim());
        }
        // The other sources' updates go on; Software Update's own check names the source that failed.
        if !said.trim().is_empty() {
            log::warn!("apt-get update: {}", said.trim());
        }
    }
    let sim = apt_get().args(["-s", "dist-upgrade"]).output().context("apt-get -s dist-upgrade")?;
    if !sim.status.success() {
        bail!("apt-get -s dist-upgrade: {}", String::from_utf8_lossy(&sim.stderr).trim());
    }
    let (mut targets, removed) = plan(&String::from_utf8_lossy(&sim.stdout));
    let apt_targets = targets.len();
    let apt_installs = apt_targets > 0;
    let snaps = snap_refreshes()?;
    targets.extend(snaps.iter().cloned());
    let questions: Vec<String> = removed.iter().map(|name| format!("remove {name}")).collect();
    targets.extend(removed.iter().map(|name| format!("-{name}")));
    if dry_run || !crate::helper::consented(&questions, accepted) || targets.is_empty() {
        return Ok(Outcome { targets, questions, committed: false });
    }
    let command = if removed.is_empty() {
        vec!["dist-upgrade".to_owned()]
    } else {
        explicit(&targets[..apt_targets], &removed, accepted)?
    };
    before_commit(&targets)?.start()?;
    if apt_installs || !removed.is_empty() {
        apt_run(&command, !removed.is_empty(), relay, &mut |e| drop(events.send(e)))?;
    }
    if !snaps.is_empty() {
        let _ = events.send(Event::Progress("snaps".into(), 0, String::new()));
        let out = Command::new("snap").arg("refresh").env("LC_ALL", "C").output().context("snap refresh")?;
        if !out.status.success() {
            bail!("snap refresh: {}", String::from_utf8_lossy(&out.stderr).trim());
        }
    }
    Ok(Outcome { targets, questions, committed: true })
}

/// Refreshes only the Andromeda source (the other lists stay as the installed system came from them), then upgrades
/// the installed packages it offers.
fn upgrade_andromeda(
    dry_run: bool,
    accepted: &[String],
    relay: Option<&Relay>,
    events: &tokio::sync::mpsc::UnboundedSender<Event>,
    before_commit: &mut dyn FnMut(&[String]) -> Result<Journal>,
) -> Result<Outcome> {
    if !dry_run {
        let source = format!("Dir::Etc::sourcelist={}", andromeda_update::repo::APT_SOURCE);
        let out = through(&mut apt_get(), relay)?
            .args(["-qq", "-o", &source, "-o", "Dir::Etc::sourceparts=-", "-o", "APT::Get::List-Cleanup=0"])
            // Else a list that is unsigned or did not come counts as "nothing new".
            .args(["-o", "APT::Update::Error-Mode=any", "update"])
            .output()
            .context("apt-get update")?;
        if !out.status.success() {
            bail!("apt-get update: {}", String::from_utf8_lossy(&out.stderr).trim());
        }
    }
    let ours = andromeda_update::repo::apt_names(std::path::Path::new(LISTS));
    if ours.is_empty() {
        bail!("no Andromeda apt source");
    }
    let mut args = vec!["install".to_owned(), "--only-upgrade".to_owned()];
    args.extend(ours.iter().cloned());
    let sim = apt_get().arg("-s").args(&args).output().context("apt-get -s install")?;
    if !sim.status.success() {
        let err = String::from_utf8_lossy(&sim.stderr);
        // Our packages depend on newer system packages than the installed system's lists offer.
        if String::from_utf8_lossy(&sim.stdout).contains("unmet dependencies") || unmet(&err) {
            bail!("{NEEDS_SYSTEM}: {}", err.trim());
        }
        bail!("apt-get -s install: {}", err.trim());
    }
    let text = String::from_utf8_lossy(&sim.stdout);
    let system = system_upgrades(&text, &ours);
    if !system.is_empty() {
        bail!("{NEEDS_SYSTEM}: {}", system.join(", "));
    }
    let (mut targets, removed) = plan(&text);
    let questions: Vec<String> = removed.iter().map(|name| format!("remove {name}")).collect();
    targets.extend(removed.iter().map(|name| format!("-{name}")));
    if dry_run || !crate::helper::consented(&questions, accepted) || targets.is_empty() {
        return Ok(Outcome { targets, questions, committed: false });
    }
    let command = if removed.is_empty() {
        pinned(&targets)
    } else {
        explicit(&targets[..targets.len() - removed.len()], &removed, accepted)?
    };
    before_commit(&targets)?.start()?;
    apt_run(&command, !removed.is_empty(), relay, &mut |e| drop(events.send(e)))?;
    Ok(Outcome { targets, questions, committed: true })
}

/// `install --only-upgrade` with the exact planned versions: lists that changed since the plan cannot widen the
/// install. A named package that is not installed stays out; apt brings it in as a dependency when one needs it.
fn pinned(installs: &[String]) -> Vec<String> {
    let mut args = vec!["install".to_owned(), "--only-upgrade".to_owned()];
    args.extend(installs.iter().filter_map(|t| t.split_once(' ')).map(|(name, version)| format!("{name}={version}")));
    args
}

/// The consented commit with removals: the pinned installs plus a `name-` for each planned removal. apt-get's
/// --no-remove refuses named removals too, so the commit runs without it; first a simulation of the same command
/// must remove only what the user accepted, or nothing is changed.
fn explicit(installs: &[String], removed: &[String], accepted: &[String]) -> Result<Vec<String>> {
    let mut args = pinned(installs);
    args.extend(removed.iter().map(|name| format!("{name}-")));
    let sim = apt_get().arg("-s").args(&args).output().context("apt-get -s install")?;
    if !sim.status.success() {
        bail!("apt-get -s install: {}: nothing was changed", String::from_utf8_lossy(&sim.stderr).trim());
    }
    let extra = unaccepted_removals(&String::from_utf8_lossy(&sim.stdout), accepted);
    if !extra.is_empty() {
        bail!("the update would also remove {}, which was not accepted: nothing was changed", extra.join(", "));
    }
    Ok(args)
}

/// Packages an `apt-get -s` plan removes that the user did not accept ("remove name").
fn unaccepted_removals(text: &str, accepted: &[String]) -> Vec<String> {
    let (_, removed) = plan(text);
    removed.into_iter().filter(|name| !crate::helper::accepts(accepted, &format!("remove {name}"))).collect()
}

/// Installed packages outside `ours` that an `apt-get -s` plan upgrades (`Inst name [old] ...`).
fn system_upgrades(text: &str, ours: &std::collections::HashSet<String>) -> Vec<String> {
    text.lines()
        .filter_map(|line| {
            let mut parts = line.strip_prefix("Inst ")?.split_whitespace();
            let name = parts.next()?;
            (parts.next()?.starts_with('[') && !ours.contains(name)).then(|| name.to_owned())
        })
        .collect()
}

/// "name version" for each pending snap refresh; none when snapd is not installed. snapd downloads with its own proxy
/// settings, so no relay is given to `snap`.
fn snap_refreshes() -> Result<Vec<String>> {
    let out = match Command::new("snap").args(["refresh", "--list"]).env("LC_ALL", "C").output() {
        Ok(out) => out,
        Err(e) if e.kind() == std::io::ErrorKind::NotFound => return Ok(Vec::new()),
        Err(e) => return Err(e).context("snap refresh --list"),
    };
    if !out.status.success() {
        bail!("snap refresh --list: {}", String::from_utf8_lossy(&out.stderr).trim());
    }
    Ok(snap_targets(&String::from_utf8_lossy(&out.stdout)))
}

/// `snap refresh --list`: a header, then `name version rev size publisher notes` rows.
fn snap_targets(text: &str) -> Vec<String> {
    text.lines()
        .skip_while(|line| !line.starts_with("Name "))
        .skip(1)
        .filter_map(|line| {
            let mut cols = line.split_whitespace();
            Some(format!("{} {}", cols.next()?, cols.next()?))
        })
        .collect()
}

/// Finishes a cut-off dpkg run: configures the unpacked packages, then completes what apt left half done. dpkg's
/// own lock dies with its process, so there is no stale lock. A package that apt would remove for it is a question, as in
/// an upgrade: while one is not in `accepted` nothing is removed, and the questions are returned.
pub fn repair(
    _targets: &[String],
    _journal_time: std::time::SystemTime,
    accepted: &[String],
    relay: Option<&Relay>,
) -> Result<Vec<String>> {
    repair_with("dpkg", "apt-get", accepted, relay)
}

fn repair_with(dpkg: &str, apt: &str, accepted: &[String], relay: Option<&Relay>) -> Result<Vec<String>> {
    let configure = Command::new(dpkg)
        .env("LC_ALL", "C")
        .env("DEBIAN_FRONTEND", "noninteractive")
        .args(["--force-confdef", "--force-confold", "--configure", "-a"])
        .stdin(Stdio::null())
        .status()
        .context("dpkg --configure -a")?;
    if !configure.success() {
        // Also when a package waits for one that was not unpacked yet: apt brings that one and configures both.
        log::warn!("dpkg --configure -a: {configure}");
    }
    let sim = apt_get_at(apt).args(["-s", "-f", "install"]).output().context("apt-get -s -f install")?;
    if !sim.status.success() {
        bail!("apt-get -s -f install: {}", String::from_utf8_lossy(&sim.stderr).trim());
    }
    let (_, removed) = plan(&String::from_utf8_lossy(&sim.stdout));
    let questions: Vec<String> = removed.iter().map(|name| format!("remove {name}")).collect();
    if !crate::helper::consented(&questions, accepted) {
        return Ok(questions);
    }
    let action = ["-f".to_owned(), "install".to_owned()];
    in_two_runs(apt, &action, relay, |step, relay| {
        let mut command = apt_get_at(apt);
        command
            .args(["-y", "-q"])
            .args(if removed.is_empty() { &["--no-remove"][..] } else { &[][..] })
            .args(step)
            .args(&action)
            .args(["-o", "Dpkg::Options::=--force-confdef", "-o", "Dpkg::Options::=--force-confold"])
            .stdin(Stdio::null());
        let fix = through(&mut command, relay)?.status().context("apt-get -f install")?;
        if !fix.success() {
            bail!("apt-get -f install: {fix}");
        }
        Ok(())
    })?;
    Ok(Vec::new())
}

/// Installs one package with what it needs. A plan that removes something stops it: nobody was asked about that.
pub fn install(
    package: &str,
    relay: Option<&Relay>,
    report: &Report,
    before_commit: &mut dyn FnMut(&[String]) -> Result<Journal>,
) -> Result<()> {
    install_with("apt-get", package, relay, report, before_commit)
}

fn install_with(
    apt: &str,
    package: &str,
    relay: Option<&Relay>,
    report: &Report,
    before_commit: &mut dyn FnMut(&[String]) -> Result<Journal>,
) -> Result<()> {
    // Old lists name files that the servers no longer have. Without a connection, or a relay, the files may still be
    // here.
    let mut update = apt_get_at(apt);
    let updated = through(&mut update, relay)
        .and_then(|command| command.args(["-qq", "update"]).output().context("apt-get update"));
    match updated {
        Ok(out) if out.status.success() => {}
        Ok(out) => log::warn!("apt-get update: {}", String::from_utf8_lossy(&out.stderr).trim()),
        Err(e) => log::warn!("apt-get update: {e:#}"),
    }
    let action = ["install".to_owned(), package.to_owned()];
    let (mut targets, removed) = simulate_at(apt, &action)?;
    if !removed.is_empty() {
        return Err(Stop::error("conflict", format!("{package} would remove {}", removed.join(", "))));
    }
    if targets.is_empty() {
        return Ok(());
    }
    let total = uris_at(apt, &action)?;
    before_commit(&targets)?.start()?;
    report(0, total);
    // The versions that were planned, and no other.
    targets.retain(|t| t.split_once(' ').is_some_and(|(name, _)| name == package));
    let pinned = targets.first().and_then(|t| t.split_once(' ')).map(|(name, version)| format!("{name}={version}"));
    let action = ["install".to_owned(), pinned.unwrap_or_else(|| package.to_owned())];
    apt_run_at(apt, &action, false, relay, &mut |Event::Progress(stage, percent, _)| {
        let part = if stage == "download" { u64::try_from(percent).unwrap_or(0) } else { 100 };
        report(total / 100 * part, total);
    })
    .map_err(|e| why(&e))
}

/// Removes one package. Its settings stay, as `apt remove` leaves them.
pub fn remove(package: &str, before_commit: &mut dyn FnMut(&[String]) -> Result<Journal>) -> Result<()> {
    let action = ["remove".to_owned(), package.to_owned()];
    let (_, removed) = simulate(&action)?;
    let others: Vec<&str> = removed.iter().map(String::as_str).filter(|name| *name != package).collect();
    if !others.is_empty() {
        return Err(Stop::error("needed", format!("{} needs {package}", others.join(", "))));
    }
    if removed.is_empty() {
        return Ok(());
    }
    before_commit(&[format!("-{package}")])?.start()?;
    apt_run(&action, true, None, &mut |_| {}).map_err(|e| why(&e))
}

/// What apt would install or upgrade, and what it would remove.
pub(super) fn simulate(action: &[String]) -> Result<(Vec<String>, Vec<String>)> {
    simulate_at("apt-get", action)
}

fn simulate_at(apt: &str, action: &[String]) -> Result<(Vec<String>, Vec<String>)> {
    let sim = apt_get_at(apt).arg("-s").args(action).output().context("apt-get -s")?;
    if !sim.status.success() {
        return Err(why(&anyhow::anyhow!("{}", String::from_utf8_lossy(&sim.stderr).trim().to_owned())));
    }
    Ok(plan(&String::from_utf8_lossy(&sim.stdout)))
}

/// Bytes that apt would download.
pub(super) fn uris(action: &[String]) -> Result<u64> {
    uris_at("apt-get", action)
}

fn print_uris(apt: &str, action: &[String]) -> Result<Output> {
    let mut command = apt_get_at(apt);
    command.args(["-qq", "-y", "--print-uris"]).args(action).output().context("apt-get --print-uris")
}

fn uris_at(apt: &str, action: &[String]) -> Result<u64> {
    Ok(uri_bytes(&String::from_utf8_lossy(&print_uris(apt, action)?.stdout)))
}

/// What apt has still to get for an action.
pub(super) struct Missing {
    /// Something that a server has.
    pub remote: bool,
    /// A file of this computer: a package file, or one of a source that is a folder.
    local: bool,
}

/// Settings of apt's own, which dpkg's scripts do not get, for a proxy that nothing listens at.
const NOWHERE: [&str; 4] =
    ["-o", "Acquire::http::Proxy=http://127.0.0.1:1/", "-o", "Acquire::https::Proxy=http://127.0.0.1:1/"];

impl Missing {
    /// The words that keep a run of apt from fetching anything from a server. apt cannot take a file of this computer
    /// with `--no-download` (it loses the file's path), so such a run is held by a proxy that does not answer.
    fn offline(&self) -> &'static [&'static str] {
        if self.local { &NOWHERE } else { &["--no-download"] }
    }
}

pub(super) fn missing(apt: &str, action: &[String]) -> Result<Missing> {
    let out = print_uris(apt, action)?;
    if !out.status.success() {
        let said: Vec<String> = String::from_utf8_lossy(&out.stderr).lines().map(str::to_owned).collect();
        bail!("apt-get {} failed ({})\n{}", action[0], out.status, failure_lines(&said).join("\n"));
    }
    let text = String::from_utf8_lossy(&out.stdout);
    let listed = || text.lines().filter(|line| line.starts_with('\''));
    Ok(Missing {
        remote: listed().any(|line| !line.starts_with("'file:")),
        local: listed().any(|line| line.starts_with("'file:")),
    })
}

/// `run` with a relay is two runs of apt, so that what dpkg runs as root never sees the relay's variables: the download
/// with them, when apt has anything to get from a server, then the rest without them and with no server to get it from.
/// A run that needs none does not ask for the relay.
fn in_two_runs(
    apt: &str,
    action: &[String],
    relay: Option<&Relay>,
    mut run: impl FnMut(&[&str], Option<&Relay>) -> Result<()>,
) -> Result<()> {
    let Some(relay) = relay else { return run(&[], None) };
    let missing = missing(apt, action)?;
    if missing.remote {
        run(&["--download-only"], Some(relay))?;
    }
    run(missing.offline(), None)
}

/// apt says it in other words since version 3.
fn unmet(text: &str) -> bool {
    text.contains("unmet dependencies") || text.contains("Unable to satisfy dependencies")
}

/// The reason word for what apt said.
pub(super) fn why(e: &anyhow::Error) -> anyhow::Error {
    let text = format!("{e:#}");
    let has = |words: &[&str]| words.iter().any(|w| text.contains(w));
    let reason = if has(&["enough free space", "No space left"]) {
        "space"
    } else if has(&["Unable to locate package", "has no installation candidate"]) {
        "gone"
    } else if has(&["cannot be authenticated", "GPG error", "not signed"]) {
        "signature"
    } else if has(&["Failed to fetch", "Unable to fetch", "Temporary failure", "Could not connect", "proxy relay"]) {
        "network"
    } else if unmet(&text) {
        "update-first"
    } else {
        "other"
    };
    Stop::error(reason, text)
}

pub(super) fn apt_run(
    action: &[String],
    remove: bool,
    relay: Option<&Relay>,
    report: &mut dyn FnMut(Event),
) -> Result<()> {
    apt_run_at("apt-get", action, remove, relay, report)
}

fn apt_run_at(
    apt: &str,
    action: &[String],
    remove: bool,
    relay: Option<&Relay>,
    report: &mut dyn FnMut(Event),
) -> Result<()> {
    in_two_runs(apt, action, relay, |step, relay| {
        // --no-remove: a removal that appears after the plan aborts instead of being taken. `remove`: `action` names
        // the accepted removals and a simulation of it removed nothing else (`explicit`).
        let mut command = apt_get_at(apt);
        command
            .args(["-y", "-q"])
            .args(if remove { &[][..] } else { &["--no-remove"][..] })
            .args(step)
            .args(action)
            .args(["-o", "APT::Status-Fd=1"])
            .args(["-o", "Dpkg::Options::=--force-confdef", "-o", "Dpkg::Options::=--force-confold"]);
        followed(through(&mut command, relay)?, &action[0], report)
    })
}

/// Runs an apt command that reports on its status fd; `what` names it when it fails.
fn followed(command: &mut Command, what: &str, report: &mut dyn FnMut(Event)) -> Result<()> {
    let mut child = command
        .stdin(Stdio::null())
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .spawn()
        .context("apt-get upgrade")?;
    // Both pipes are drained at once: an undrained one could fill and stall apt. Every line also goes to the journal.
    let stderr = child.stderr.take().map(|pipe| {
        std::thread::spawn(move || {
            let mut lines = Vec::new();
            for line in BufReader::new(pipe).lines().map_while(Result::ok) {
                eprintln!("{line}");
                lines.push(line);
            }
            lines
        })
    });
    let mut output = Vec::new();
    if let Some(stdout) = child.stdout.take() {
        for line in BufReader::new(stdout).lines().map_while(Result::ok) {
            if let Some(event) = status(&line) {
                report(event);
            } else {
                eprintln!("{line}");
                // `pmerror:pkg:percent:text`: dpkg's error for one package.
                output.push(match line.strip_prefix("pmerror:") {
                    Some(rest) => format!("E: {}", rest.splitn(3, ':').skip(2).collect::<String>()),
                    None => line,
                });
            }
        }
    }
    let code = child.wait().context("apt-get upgrade")?;
    output.extend(stderr.and_then(|thread| thread.join().ok()).unwrap_or_default());
    if !code.success() {
        bail!("apt-get {what} failed ({code})\n{}", failure_lines(&output).join("\n"));
    }
    Ok(())
}

/// The lines of an apt run that say why it failed: apt's `E:` lines and dpkg's errors with the packages they name.
/// Without any, the last lines of the run.
fn failure_lines(output: &[String]) -> Vec<String> {
    const MAX: usize = 10;
    let mut lines = Vec::new();
    let mut packages = false;
    for line in output {
        let error = line.starts_with("E: ") || line.starts_with("dpkg: error") || line.contains("returned error exit");
        packages = line.starts_with("Errors were encountered") || (packages && line.starts_with(' '));
        if error || packages {
            lines.push(line.trim().to_owned());
        }
    }
    if lines.is_empty() {
        lines = output.iter().rev().take(5).rev().map(|line| line.trim().to_owned()).collect();
    }
    lines.dedup();
    lines.truncate(MAX);
    lines
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn an_install_knows_its_trouble() {
        let reason = |text: &str| crate::apps::reason_of(&why(&anyhow::anyhow!("{text}")));
        assert_eq!(reason("E: Unable to locate package x"), "gone");
        assert_eq!(reason("E: You don't have enough free space in /var/cache/apt/archives/."), "space");
        assert_eq!(reason("E: Failed to fetch http://a  Temporary failure resolving 'a'"), "network");
        assert_eq!(reason("E: Unable to correct problems, you have held broken packages."), "other");
    }

    #[test]
    fn plan_lists_upgrades_and_removals() {
        let text = "Inst apt [3.2.0] (3.2.1ubuntu0.1 Ubuntu:26.04/resolute-security [amd64])\n\
            Conf apt (3.2.1ubuntu0.1 Ubuntu:26.04/resolute-security [amd64])\n\
            Remv oldpkg [1.0]\n";
        let (targets, removed) = plan(text);
        assert_eq!(targets, ["apt 3.2.1ubuntu0.1"]);
        assert_eq!(removed, ["oldpkg"]);
    }

    pub(super) const FROM_A_SERVER: &str = "'http://repo.invalid/lib.deb' lib_2_amd64.deb 7 \n";
    pub(super) const FROM_HERE: &str = "'file:/var/lib/x/app.deb' app_1_all.deb 7 \n";

    /// Stand-ins for dpkg and apt-get that write down how they are called. The plan of `-s` is `plan`; `--print-uris`
    /// lists what the file `uris` holds, at first one file that a server has.
    pub(super) fn stand_ins(dir: &std::path::Path, plan: &str) -> (String, String) {
        let calls = dir.join("calls").display().to_string();
        std::fs::write(dir.join("plan"), plan).unwrap();
        std::fs::write(dir.join("uris"), FROM_A_SERVER).unwrap();
        let tool = |name: &str, body: &str| {
            let file = dir.join(name);
            let text = dir.join(format!("{name}.sh"));
            std::fs::write(&text, format!("#!/bin/sh\n{body}\n")).unwrap();
            // Another process makes the program: a child that another test starts could hold a file written here open
            // for writing, and then it does not start.
            assert!(Command::new("install").args(["-m", "755"]).args([&text, &file]).status().unwrap().success());
            file.display().to_string()
        };
        let apt = format!(
            "case \" $* \" in *' -s '*) cat {} ;; *' --print-uris '*) cat {} ;; \
             *) echo \"apt $* via $http_proxy $https_proxy\" >> {calls} ;; esac",
            dir.join("plan").display(),
            dir.join("uris").display()
        );
        (tool("dpkg", &format!("echo \"dpkg $*\" >> {calls}")), tool("apt-get", &apt))
    }

    #[test]
    fn a_repair_asks_before_it_removes_a_package() {
        let dir = tempfile::tempdir().unwrap();
        let ran = || std::fs::read_to_string(dir.path().join("calls")).unwrap_or_default().contains("apt ");
        let (dpkg, apt) = stand_ins(dir.path(), "Inst lib [1] (2 Ubuntu:26.04 [amd64])\nRemv app [2]\n");
        assert_eq!(repair_with(&dpkg, &apt, &[], None).unwrap(), ["remove app"]);
        assert_eq!(repair_with(&dpkg, &apt, &["remove other".to_owned()], None).unwrap(), ["remove app"]);
        assert!(!ran());
        assert!(repair_with(&dpkg, &apt, &["remove app".to_owned()], None).unwrap().is_empty());
        assert!(ran());
    }

    /// The relay whose address file, under `dir`, names `address`, and that address.
    fn relay_named(dir: &std::path::Path, address: std::net::SocketAddr) -> (Relay, String) {
        let uid = rustix::process::getuid().as_raw();
        let folder = dir.join(uid.to_string()).join("andromeda-proxy");
        std::fs::create_dir_all(&folder).unwrap();
        let url = format!("http://{address}");
        std::fs::write(folder.join("address"), format!("{url}\n")).unwrap();
        (Relay::find(dir, uid, |_| None).unwrap(), url)
    }

    /// A relay that is gone: its port is held by a socket that does not listen.
    pub(super) fn gone(dir: &std::path::Path) -> (std::os::fd::OwnedFd, Relay, String) {
        use rustix::net::{AddressFamily, SocketType, bind, getsockname, socket};
        let held = socket(AddressFamily::INET, SocketType::STREAM, None).unwrap();
        bind(&held, &std::net::SocketAddr::from(([127, 0, 0, 1], 0))).unwrap();
        let (relay, url) = relay_named(dir, getsockname(&held).unwrap().try_into().unwrap());
        (held, relay, url)
    }

    /// The runs of apt-get so far that change or download something.
    fn runs(dir: &std::path::Path) -> Vec<String> {
        let calls = std::fs::read_to_string(dir.join("calls")).unwrap_or_default();
        std::fs::write(dir.join("calls"), "").unwrap();
        calls.lines().filter(|call| call.starts_with("apt ")).map(str::to_owned).collect()
    }

    fn lists(dir: &std::path::Path, uris: &str) {
        std::fs::write(dir.join("uris"), uris).unwrap();
    }

    fn upgrade_run(apt: &str, relay: &Relay) -> Result<()> {
        apt_run_at(apt, &["dist-upgrade".to_owned()], false, Some(relay), &mut |_| {})
    }

    const PLAN: &str = "Inst lib [1] (2 Ubuntu:26.04 [amd64])\n";

    #[test]
    fn what_downloads_gets_the_relay_and_what_installs_does_not() {
        let dir = tempfile::tempdir().unwrap();
        let listener = std::net::TcpListener::bind("127.0.0.1:0").unwrap();
        let (relay, url) = relay_named(dir.path(), listener.local_addr().unwrap());
        let (dpkg, apt) = stand_ins(dir.path(), PLAN);
        let via = format!(" via {url} {url}");

        assert!(repair_with(&dpkg, &apt, &[], Some(&relay)).unwrap().is_empty());
        let repair = runs(dir.path());
        upgrade_run(&apt, &relay).unwrap();
        for [download, install] in [repair, runs(dir.path())].map(|two| <[String; 2]>::try_from(two).unwrap()) {
            assert!(download.contains(" --no-remove --download-only ") && download.ends_with(&via), "{download}");
            assert!(install.contains(" --no-remove --no-download ") && !install.contains(&url), "{install}");
        }
    }

    #[test]
    fn a_file_of_this_computer_is_installed_with_no_server_to_reach() {
        let dir = tempfile::tempdir().unwrap();
        let listener = std::net::TcpListener::bind("127.0.0.1:0").unwrap();
        let (relay, url) = relay_named(dir.path(), listener.local_addr().unwrap());
        let (_, apt) = stand_ins(dir.path(), PLAN);
        let nowhere = " -o Acquire::http::Proxy=http://127.0.0.1:1/ -o Acquire::https::Proxy=http://127.0.0.1:1/ ";
        let installs = |install: &str| {
            assert!(install.contains(nowhere) && !install.contains("--no-download"), "{install}");
            assert!(!install.contains(&url), "{install}");
        };

        lists(dir.path(), &format!("{FROM_HERE}{FROM_A_SERVER}"));
        upgrade_run(&apt, &relay).unwrap();
        let [download, install] = <[String; 2]>::try_from(runs(dir.path())).unwrap();
        assert!(download.contains("--download-only") && download.contains(&url), "{download}");
        installs(&install);

        lists(dir.path(), FROM_HERE);
        upgrade_run(&apt, &relay).unwrap();
        let [install] = <[String; 1]>::try_from(runs(dir.path())).unwrap();
        installs(&install);
    }

    #[test]
    fn a_relay_that_is_gone_stops_only_what_has_to_be_downloaded() {
        let dir = tempfile::tempdir().unwrap();
        let (_held, relay, url) = gone(dir.path());
        let (dpkg, apt) = stand_ins(dir.path(), PLAN);

        lists(dir.path(), "");
        assert!(repair_with(&dpkg, &apt, &[], Some(&relay)).unwrap().is_empty());
        upgrade_run(&apt, &relay).unwrap();
        let installs = runs(dir.path());
        assert_eq!(installs.len(), 2, "{installs:?}");
        assert!(installs.iter().all(|run| run.contains("--no-download") && !run.contains(&url)), "{installs:?}");

        lists(dir.path(), FROM_A_SERVER);
        let why = format!("the proxy relay: nothing listens at the proxy relay's address {url}");
        for refused in [repair_with(&dpkg, &apt, &[], Some(&relay)).map(drop), upgrade_run(&apt, &relay)] {
            let refused = refused.unwrap_err();
            assert_eq!((crate::apps::reason_of(&refused), format!("{refused:#}")), ("network", why.clone()));
        }
        assert_eq!(runs(dir.path()), Vec::<String>::new());
    }

    #[test]
    fn an_app_whose_files_are_here_installs_while_the_relay_is_gone() {
        let dir = tempfile::tempdir().unwrap();
        let (_held, relay, url) = gone(dir.path());
        let (_, apt) = stand_ins(dir.path(), "Inst app (1 Ubuntu:26.04 [amd64])\n");
        lists(dir.path(), "");
        let report: Report = std::rc::Rc::new(|_, _| {});
        let mut journal = |targets: &[String]| crate::guard::begin(dir.path(), targets);
        install_with(&apt, "app", Some(&relay), &report, &mut journal).unwrap();
        // No refresh of the lists, which needs the relay, and the install of what is here.
        let [install] = <[String; 1]>::try_from(runs(dir.path())).unwrap();
        assert!(install.contains("--no-download install app=1") && !install.contains(&url), "{install}");
    }

    #[test]
    fn a_package_that_waits_for_another_does_not_end_the_repair() {
        let dir = tempfile::tempdir().unwrap();
        let (_, apt) = stand_ins(dir.path(), "Inst lib [1] (2 Ubuntu:26.04 [amd64])\n");
        assert!(repair_with("false", &apt, &[], None).unwrap().is_empty());
        assert!(std::fs::read_to_string(dir.path().join("calls")).unwrap().contains("-f install"));
        assert!(repair_with("false", "false", &[], None).is_err(), "nothing helped");
    }

    #[test]
    fn a_repair_without_removals_stays_without_them() {
        let dir = tempfile::tempdir().unwrap();
        let (dpkg, apt) = stand_ins(dir.path(), "Inst lib [1] (2 Ubuntu:26.04 [amd64])\n");
        assert!(repair_with(&dpkg, &apt, &[], None).unwrap().is_empty());
        let calls = std::fs::read_to_string(dir.path().join("calls")).unwrap();
        assert!(calls.lines().any(|call| call.starts_with("apt ") && call.contains(" --no-remove ")), "{calls}");
    }

    #[test]
    fn a_removal_the_user_did_not_accept_stops_the_commit() {
        let text = "Inst apt [3.2.0] (3.2.1 Ubuntu:26.04 [amd64])\nRemv oldpkg [1.0]\nRemv libgone [2.0]\n";
        let accepted = vec!["remove oldpkg".to_owned()];
        assert_eq!(unaccepted_removals(text, &accepted), ["libgone"]);
        assert!(unaccepted_removals("Remv oldpkg [1.0]\n", &accepted).is_empty());
    }

    #[test]
    fn a_failed_run_names_the_apt_and_dpkg_errors() {
        let output: Vec<String> = [
            "Setting up linux-image-6.17.0-9-generic (6.17.0-9.9) ...",
            "dpkg: error processing package linux-image-6.17.0-9-generic (--configure):",
            " installed linux-image-6.17.0-9-generic package post-installation script subprocess returned error exit status 1",
            "Processing triggers for man-db (2.13.1-1) ...",
            "Errors were encountered while processing:",
            " linux-image-6.17.0-9-generic",
            "E: Sub-process /usr/bin/dpkg returned an error code (1)",
        ]
        .map(String::from)
        .into();
        assert_eq!(
            failure_lines(&output),
            [
                "dpkg: error processing package linux-image-6.17.0-9-generic (--configure):",
                "installed linux-image-6.17.0-9-generic package post-installation script subprocess returned error exit status 1",
                "Errors were encountered while processing:",
                "linux-image-6.17.0-9-generic",
                "E: Sub-process /usr/bin/dpkg returned an error code (1)",
            ]
        );
        let quiet: Vec<String> = ["a", "b", "c", "d", "e", "f"].map(String::from).into();
        assert_eq!(failure_lines(&quiet), ["b", "c", "d", "e", "f"]);
    }

    #[test]
    fn snap_targets_skip_the_header() {
        let text = "Name     Version  Rev   Size  Publisher  Notes\nfirefox  133.0-2  5361  92MB  mozilla✓   -\n";
        assert_eq!(snap_targets(text), ["firefox 133.0-2"]);
    }

    #[test]
    fn status_lines_become_progress() {
        let Some(Event::Progress(stage, percent, package)) = status("pmstatus:apt:42.8571:Unpacking apt (amd64)")
        else {
            panic!("no event");
        };
        assert_eq!((stage.as_str(), percent, package.as_str()), ("install", 42, "apt"));
        assert!(status("Reading package lists...").is_none());
    }
}
