//! A Debian package that a person downloaded. apt installs it with what it needs, and when that fails or is cancelled,
//! the computer gets back what it had: the packages that came go, and the ones that went or changed come again from
//! copies made before. Blocking.

use std::collections::BTreeMap;
use std::fs::{self, File};
use std::io::{Read, Seek, Write};
use std::os::unix::fs::{DirBuilderExt, OpenOptionsExt};
use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};
use std::sync::atomic::{AtomicBool, Ordering};
use std::time::{Duration, SystemTime, UNIX_EPOCH};

use andromeda_packages::files::{Record, package_name};
use andromeda_rt::proxy::Relay;
use anyhow::{Context, Result, bail, ensure};
use sha2::{Digest, Sha256};

use super::{Event, apt_get, apt_get_at, apt_run, missing, simulate, through, uris, why};
use crate::apps::{Report, Stop, Wanted, reason_of};
use crate::guard::Journal;

/// Where scripts put a source of the maker's own and its key.
const SOURCES: [&str; 4] =
    ["/etc/apt/sources.list.d", "/etc/apt/trusted.gpg.d", "/etc/apt/keyrings", "/usr/share/keyrings"];
const SPARE: u64 = 200 * 1024 * 1024;

/// The helper's own folder for one install; gone with it.
struct Work(PathBuf);

impl Work {
    fn new(state_dir: &Path) -> Result<Self> {
        let folder = state_dir.join("incoming");
        // Left by a run that was cut off.
        let _ = fs::remove_dir_all(&folder);
        fs::DirBuilder::new().mode(0o755).create(&folder)?;
        Ok(Self(folder))
    }
}

impl Drop for Work {
    fn drop(&mut self) {
        let _ = fs::remove_dir_all(&self.0);
    }
}

fn output(command: &mut Command) -> Result<String> {
    let out = command.env("LC_ALL", "C").stdin(Stdio::null()).output().with_context(|| format!("{command:?}"))?;
    if !out.status.success() {
        bail!("{}: {}", command.get_program().display(), String::from_utf8_lossy(&out.stderr).trim());
    }
    Ok(String::from_utf8_lossy(&out.stdout).into_owned())
}

/// Copies the caller's file, which the caller could still change, and checks that it is the one the person saw.
fn take(file: &mut File, sha256: &str, target: &Path) -> Result<()> {
    let meta = file.metadata()?;
    ensure!(meta.is_file(), "not a file");
    let free = rustix::fs::statvfs(target.parent().context("no folder")?)?;
    if meta.len().saturating_add(SPARE) > free.f_bavail.saturating_mul(free.f_frsize) {
        return Err(Stop::error("space", format!("{} bytes are needed", meta.len())));
    }
    let mut copy = fs::OpenOptions::new().write(true).create_new(true).mode(0o644).open(target)?;
    let (mut hash, mut part) = (Sha256::new(), vec![0; 1024 * 1024]);
    // Whoever read it before left it somewhere else.
    file.rewind()?;
    let mut from = file.take(meta.len());
    loop {
        let got = from.read(&mut part)?;
        if got == 0 {
            break;
        }
        hash.update(&part[..got]);
        copy.write_all(&part[..got])?;
    }
    let found = hash.finalize().iter().fold(String::new(), |text, byte| text + &format!("{byte:02x}"));
    if found != sha256 {
        return Err(Stop::error("changed", "the file changed since it was looked at"));
    }
    Ok(())
}

/// Version by name of every installed package, and the names of all that are on the disk in any state.
#[derive(Debug, Default, PartialEq, Eq)]
struct Packages {
    whole: BTreeMap<String, String>,
    any: BTreeMap<String, String>,
}

impl Packages {
    fn now() -> Result<Self> {
        let format = "-f=${db:Status-Status} ${binary:Package} ${Version}\n";
        Ok(Self::read(&output(Command::new("dpkg-query").args(["-W", format]))?))
    }

    fn read(text: &str) -> Self {
        let mut found = Self::default();
        for line in text.lines() {
            let mut words = line.split(' ');
            let (Some(state), Some(name), version) = (words.next(), words.next(), words.next().unwrap_or_default())
            else {
                continue;
            };
            // "libc6:amd64" and "libc6:i386" are two.
            if !matches!(state, "not-installed" | "config-files") {
                found.any.insert(name.to_owned(), version.to_owned());
            }
            if state == "installed" {
                found.whole.insert(name.to_owned(), version.to_owned());
            }
        }
        found
    }

    /// Here now and not in `before`.
    fn new_since(&self, before: &Self) -> Vec<String> {
        self.any.keys().filter(|name| !before.any.contains_key(*name)).cloned().collect()
    }

    /// Whole in `before` and not now.
    fn lost_since(&self, before: &Self) -> Vec<String> {
        before.whole.keys().filter(|name| !self.whole.contains_key(*name)).cloned().collect()
    }
}

fn plain(name: &str) -> &str {
    name.split(':').next().unwrap_or(name)
}

fn sources() -> Vec<PathBuf> {
    let entries = SOURCES.iter().filter_map(|dir| fs::read_dir(dir).ok()).flatten().flatten();
    entries.map(|entry| entry.path()).collect()
}

/// Deletes the ones that a script made; one that a package owns goes with its package.
fn drop_sources(files: &[PathBuf]) {
    for file in files {
        let ours = SOURCES.iter().any(|dir| file.parent() == Some(Path::new(dir)));
        let owned = Command::new("dpkg").arg("-S").arg(file).output().is_ok_and(|out| out.status.success());
        if ours && !owned {
            let _ = fs::remove_file(file);
        }
    }
}

/// Everything the person has to say yes to first.
fn questions(text: &str, removed: &[String]) -> Vec<String> {
    let mut asks: Vec<String> = removed.iter().map(|name| format!("remove {name}")).collect();
    if text.contains("The following packages will be DOWNGRADED:") {
        asks.push("downgrade".to_owned());
    }
    asks
}

struct Plan {
    /// "name version" of what comes.
    targets: Vec<String>,
    removed: Vec<String>,
    asks: Vec<String>,
    download: u64,
}

/// The words for apt: what it fetches goes to a folder that is gone afterwards, also after a cancel.
fn action(file: &Path) -> Vec<String> {
    let archives = file.with_file_name("archives");
    let archives = format!("Dir::Cache::archives={}", archives.display());
    let file = file.to_string_lossy().into_owned();
    vec!["-o".to_owned(), archives, "--allow-downgrades".to_owned(), "install".to_owned(), file]
}

fn plan(file: &Path) -> Result<Plan> {
    let action = action(file);
    let (targets, removed) = simulate(&action)?;
    let text = output(apt_get().arg("-s").args(&action))?;
    let asks = questions(&text, &removed);
    let download = if targets.len() > 1 { uris(&action)? } else { 0 };
    Ok(Plan { targets, removed, asks, download })
}

/// What apt would do with the file, which the person agreed to.
fn agreed(file: &Path, package: &str, accepted: &[String], stop: &AtomicBool, relay: Option<&Relay>) -> Result<Plan> {
    let plan = match plan(file) {
        // Everything it needs is here.
        Ok(plan) if plan.targets.len() <= 1 => plan,
        _ => {
            // Old lists name files that the servers no longer have. Without a connection the files may still be here.
            let updated = through(&mut apt_get(), relay)
                .and_then(|command| watched(command.args(["-qq", "update"]), stop, &mut |_| {}));
            if let Err(e) = updated {
                if stop.load(Ordering::SeqCst) {
                    return Err(e);
                }
                log::warn!("apt-get update: {e:#}");
            }
            self::plan(file)?
        }
    };
    if let Some(part) = plan.removed.iter().find(|name| name.starts_with("andromeda")) {
        return Err(Stop::error("conflict", format!("{package} would remove {part}, a part of this desktop")));
    }
    let open: Vec<&String> = plan.asks.iter().filter(|ask| !accepted.contains(ask)).collect();
    if !open.is_empty() {
        let list = open.iter().map(|s| s.as_str()).collect::<Vec<_>>().join(", ");
        return Err(Stop::error("conflict", format!("{package}: not agreed to: {list}")));
    }
    Ok(plan)
}

/// Installs the package that is `wanted`, with `accepted`, the questions the person said yes to. `stop` is set when the
/// person cancels.
/// `report` gets bytes: first the ones of the download, then the size of the file as dpkg goes on.
pub fn install(
    mut source: File,
    wanted: &Wanted,
    state_dir: &Path,
    stop: &AtomicBool,
    relay: Option<&Relay>,
    report: &Report,
    before_commit: &mut dyn FnMut(&[String]) -> Result<Journal>,
) -> Result<()> {
    let stopped = || stop.load(Ordering::SeqCst);
    let cancelled = || Stop::error("cancelled", "cancelled");
    // The password is given: whoever waits sees that it goes on.
    report(0, source.metadata()?.len());
    let work = Work::new(state_dir)?;
    let file = work.0.join("app.deb");
    take(&mut source, &wanted.sha256, &file)?;
    let size = fs::metadata(&file)?.len();
    let field = |name: &str| {
        Ok::<_, anyhow::Error>(output(Command::new("dpkg-deb").arg("-f").arg(&file).arg(name))?.trim().to_owned())
    };
    let (package, version) = (field("Package")?, field("Version")?);
    ensure!(package_name(&package), "not a package name: {package:?}");
    if (package.as_str(), version.as_str()) != (wanted.named.package.as_str(), wanted.named.version.as_str()) {
        return Err(Stop::error(
            "changed",
            format!("the password was given for {}, not {package}", wanted.named.package),
        ));
    }
    fs::create_dir_all(file.with_file_name("archives").join("partial"))?;

    let mut plan = agreed(&file, &package, &wanted.accepted, stop, relay)?;
    if stopped() {
        return Err(cancelled());
    }

    let total = plan.download + size;
    report(0, total);
    let mut action = action(&file);
    // What goes is named, so nothing else can.
    action.extend(plan.removed.iter().map(|name| format!("{name}-")));
    if plan.targets.len() > 1 {
        fetch("apt-get", &action, stop, relay, &|percent| report(plan.download / 100 * percent, total))?;
    }
    if stopped() {
        return Err(cancelled());
    }

    let before = Packages::now()?;
    let sources_before = sources();
    let back = work.0.join("back");
    // The copies hold settings that only root may read.
    fs::DirBuilder::new().mode(0o700).create(&back)?;
    let mut changes = plan.removed.clone();
    changes.extend(before.whole.keys().filter(|name| plain(name) == package).cloned());
    for name in &changes {
        keep(name, &back).with_context(|| format!("a copy of {name}"))?;
    }
    let folder = state_dir.join("files");
    let old = Record::get(&folder, &package);
    plan.targets.retain(|target| target.split(' ').next() != Some(&package));
    let mut brought: Vec<String> =
        plan.targets.iter().filter_map(|t| t.split(' ').next()).map(ToOwned::to_owned).collect();
    brought.retain(|name| !before.any.keys().any(|here| plain(here) == plain(name)));
    if let Some(old) = &old {
        brought.extend(old.brought.iter().cloned());
    }
    let now = SystemTime::now().duration_since(UNIX_EPOCH).map_or(0, |d| i64::try_from(d.as_secs()).unwrap_or(0));
    let since = old.as_ref().map_or(now, |old| old.since);
    let mut record = Record {
        package: package.clone(),
        version,
        brought,
        sources: old.as_ref().map(|o| o.sources.clone()).unwrap_or_default(),
        since,
    };
    let mut targets = plan.targets.clone();
    targets.push(package.clone());
    before_commit(&targets)?.start()?;
    // Before the commit: after a power cut the boot's repair finishes the install, and it still can go again.
    record.save(&folder)?;

    let done = apt_run(&action, true, relay, &mut |Event::Progress(_, percent, _)| {
        report(plan.download + size / 100 * u64::try_from(percent).unwrap_or(0), total);
    });
    let failure = match done {
        Ok(()) if stopped() => cancelled(),
        Ok(()) => {
            record.sources.extend(sources().into_iter().filter(|file| !sources_before.contains(file)));
            record.sources.sort();
            record.sources.dedup();
            record.save(&folder)?;
            report(total, total);
            return Ok(());
        }
        Err(e) => why(&e),
    };
    log::warn!("{package}: {failure:#}; putting everything back");
    match old {
        Some(old) => old.save(&folder)?,
        None => Record::forget(&folder, &package),
    }
    let made: Vec<PathBuf> = sources().into_iter().filter(|file| !sources_before.contains(file)).collect();
    if let Err(e) = undo(&before, &back, &made) {
        return Err(Stop::error("half", format!("{failure:#}; and then: {e:#}")));
    }
    // dpkg's "failed" of a script that is not ours has no better word.
    Err(if reason_of(&failure) == "other" { Stop::error("script", format!("{failure:#}")) } else { failure })
}

/// The download alone, which can end at any moment. With a relay, only when a server has something to give.
fn fetch(apt: &str, action: &[String], stop: &AtomicBool, relay: Option<&Relay>, report: &dyn Fn(u64)) -> Result<()> {
    if relay.is_some() && !missing(apt, action)?.remote {
        return Ok(());
    }
    let mut command = apt_get_at(apt);
    through(&mut command, relay)?.args(["-y", "-q", "--download-only", "-o", "APT::Status-Fd=1"]).args(action);
    watched(&mut command, stop, &mut |line| {
        if let Some(Event::Progress(_, percent, _)) = super::status(line) {
            report(u64::try_from(percent).unwrap_or(0));
        }
    })
}

/// Runs a command that changes nothing on the system, line by line, and ends it when `stop` is set.
fn watched(command: &mut Command, stop: &AtomicBool, said: &mut dyn FnMut(&str)) -> Result<()> {
    let mut child =
        command.stdin(Stdio::null()).stdout(Stdio::piped()).stderr(Stdio::piped()).spawn().context("apt-get")?;
    let (out, err) = (child.stdout.take(), child.stderr.take());
    let text = std::thread::spawn(move || {
        let mut text = String::new();
        let _ = err.map(|mut err| err.read_to_string(&mut text));
        text
    });
    let (send, lines) = std::sync::mpsc::channel();
    std::thread::spawn(move || {
        let Some(out) = out else { return };
        for line in std::io::BufRead::lines(std::io::BufReader::new(out)).map_while(Result::ok) {
            if send.send(line).is_err() {
                return;
            }
        }
    });
    loop {
        match lines.recv_timeout(Duration::from_millis(100)) {
            Ok(line) => said(&line),
            Err(std::sync::mpsc::RecvTimeoutError::Disconnected) => break,
            Err(std::sync::mpsc::RecvTimeoutError::Timeout) => {}
        }
        if stop.load(Ordering::SeqCst) {
            let _ = child.kill();
            let _ = child.wait();
            return Err(Stop::error("cancelled", "cancelled"));
        }
    }
    let done = child.wait()?;
    let text = text.join().unwrap_or_default();
    ensure!(done.success(), why(&anyhow::anyhow!("{}", text.trim().to_owned())));
    Ok(())
}

/// Makes a package again from what is installed, settings included, so it can come back also when no source has it.
fn keep(name: &str, folder: &Path) -> Result<()> {
    let root = folder.join("root");
    let _ = fs::remove_dir_all(&root);
    fs::create_dir(&root)?;
    let list = output(Command::new("dpkg-query").args(["-L", name]))?;
    let files: Vec<&str> = list
        .lines()
        .filter_map(|line| line.strip_prefix('/'))
        .filter(|path| !path.is_empty() && *path != "." && fs::symlink_metadata(Path::new("/").join(path)).is_ok())
        .collect();
    let names = folder.join("names");
    fs::write(&names, files.join("\0"))?;
    let archive = folder.join("files.tar");
    let tar = |args: &[&std::ffi::OsStr]| output(Command::new("tar").args(args)).map(drop);
    let words = ["-C", "/", "--no-recursion", "--null", "--verbatim-files-from", "-cpf"].map(std::ffi::OsStr::new);
    tar(&[&words[..], &[archive.as_os_str(), "-T".as_ref(), names.as_os_str()]].concat())?;
    tar(&["-C".as_ref(), root.as_os_str(), "-xpf".as_ref(), archive.as_os_str()])?;
    fs::remove_file(&archive)?;

    let control = root.join("DEBIAN");
    fs::create_dir(&control)?;
    let about = output(Command::new("dpkg-query").args(["-s", name]))?;
    let mut text = String::new();
    let mut skip = false;
    for line in about.lines() {
        if !line.starts_with(' ') {
            skip = ["Status:", "Conffiles:", "Config-Version:"].iter().any(|key| line.starts_with(key));
        }
        if !skip {
            text.push_str(line);
            text.push('\n');
        }
    }
    fs::write(control.join("control"), text)?;
    let info = Path::new("/var/lib/dpkg/info");
    for part in
        ["preinst", "postinst", "prerm", "postrm", "config", "templates", "triggers", "shlibs", "symbols", "conffiles"]
    {
        let found = [format!("{name}.{part}"), format!("{}.{part}", plain(name))].map(|file| info.join(file));
        if let Some(file) = found.iter().find(|file| file.is_file()) {
            fs::copy(file, control.join(part))?;
        }
    }
    let target = folder.join(format!("{}.deb", name.replace(':', "_")));
    output(Command::new("dpkg-deb").args(["-Znone", "-b"]).arg(&root).arg(target))?;
    fs::remove_dir_all(&root)?;
    fs::remove_file(names)?;
    Ok(())
}

fn dpkg(args: &[&str], more: &[String]) -> Result<()> {
    output(Command::new("dpkg").env("DEBIAN_FRONTEND", "noninteractive").args(args).args(more)).map(drop)
}

/// Brings the packages back to `before`: the copies in `back` go in again, what came goes.
fn undo(before: &Packages, back: &Path, made: &[PathBuf]) -> Result<()> {
    let copies = fs::read_dir(back)?.flatten().map(|entry| entry.path());
    let copies: Vec<String> = copies
        .filter(|p| p.extension().is_some_and(|e| e == "deb"))
        .map(|p| p.to_string_lossy().into_owned())
        .collect();
    let added = Packages::now()?.new_since(before);
    if !added.is_empty() && dpkg(&["--purge", "--force-depends", "--force-remove-reinstreq"], &added).is_err() {
        // A script of the package itself stands in the way of its removal.
        for name in &added {
            for part in ["prerm", "postrm"] {
                for file in [format!("{name}.{part}"), format!("{}.{part}", plain(name))] {
                    let _ = fs::remove_file(Path::new("/var/lib/dpkg/info").join(file));
                }
            }
        }
        dpkg(&["--purge", "--force-depends", "--force-remove-reinstreq"], &added)?;
    }
    if !copies.is_empty() {
        dpkg(&["-i", "--force-depends", "--force-confold", "--force-conflicts"], &copies)?;
    }
    drop_sources(made);
    // Dependencies that only got newer stay newer, as after any update.
    dpkg(&["--force-confdef", "--force-confold", "--configure", "-a"], &[])?;
    let now = Packages::now()?;
    let (left, lost) = (now.new_since(before), now.lost_since(before));
    ensure!(left.is_empty() && lost.is_empty(), "left behind: {left:?}, not back: {lost:?}");
    Ok(())
}

/// Removes a package that came from a file, with its settings and everything that came with it and that nothing else
/// needs.
pub fn remove(
    package: &str,
    state_dir: &Path,
    relay: Option<&Relay>,
    before_commit: &mut dyn FnMut(&[String]) -> Result<Journal>,
) -> Result<()> {
    let folder = state_dir.join("files");
    let record = Record::get(&folder, package)
        .ok_or_else(|| Stop::error("gone", format!("{package} did not come from a file")))?;
    let words = |parts: &[&str]| parts.iter().map(|part| (*part).to_owned()).collect::<Vec<_>>();
    let (_, removed) = simulate(&words(&["purge", package]))?;
    if removed.is_empty() {
        Record::forget(&folder, package);
        return Ok(());
    }
    let others: Vec<&str> = removed.iter().map(|n| plain(n)).filter(|name| *name != package).collect();
    if !others.is_empty() {
        return Err(Stop::error("needed", format!("{} needs {package}", others.join(", "))));
    }
    // What apt would clean up now, but only the part that this package brought. The rest of the system did without those
    // before, so that something recommends one is no reason to keep it.
    let loose = ["-o", "APT::AutoRemove::RecommendsImportant=0", "-o", "APT::AutoRemove::SuggestsImportant=0"];
    let (_, unused) = simulate(&words(&[&loose[..], &["--auto-remove", "purge", package]].concat()))?;
    let came = |name: &String| record.brought.iter().any(|came| plain(came) == plain(name));
    let brought: Vec<String> = unused.into_iter().filter(|name| came(name)).collect();
    let mut targets = vec![format!("-{package}")];
    targets.extend(brought.iter().map(|name| format!("-{name}")));
    before_commit(&targets)?.start()?;
    apt_run(&words(&["purge", package]), true, None, &mut |_| {}).map_err(|e| why(&e))?;
    drop_sources(&record.sources);
    Record::forget(&folder, package);
    // The app is gone whatever comes now: a package can refuse to go, as sudo does where root has no password.
    if let Err(e) = remove_brought(brought) {
        log::warn!("{package}: what came with it: {e:#}");
        let _ = dpkg(&["--force-confdef", "--force-confold", "--configure", "-a"], &[]);
        let _ = apt_run(&words(&["-f", "install"]), false, relay, &mut |_| {});
    }
    Ok(())
}

fn remove_brought(brought: Vec<String>) -> Result<()> {
    if brought.is_empty() {
        return Ok(());
    }
    let mut action = vec!["purge".to_owned()];
    action.extend(brought);
    let (_, all) = simulate(&action)?;
    if let Some(other) = all.iter().find(|name| !action.contains(name)) {
        bail!("{other} needs a part of it");
    }
    apt_run(&action, true, None, &mut |_| {})
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_package_file_with_nothing_to_download_does_not_ask_for_the_relay() {
        use super::super::tests::{FROM_A_SERVER, FROM_HERE, gone, stand_ins};

        let dir = tempfile::tempdir().unwrap();
        let (_held, relay, _) = gone(dir.path());
        let (_, apt) = stand_ins(dir.path(), "");
        let fetched = |uris: &str| {
            fs::write(dir.path().join("uris"), uris).unwrap();
            let action = ["install".to_owned(), "/var/lib/x/app.deb".to_owned()];
            fetch(&apt, &action, &AtomicBool::new(false), Some(&relay), &|_| {})
        };
        fetched(FROM_HERE).unwrap();
        assert_eq!(reason_of(&fetched(&format!("{FROM_HERE}{FROM_A_SERVER}")).unwrap_err()), "network");
        assert!(!dir.path().join("calls").exists());
    }

    #[test]
    fn what_came_and_what_went_is_told_by_name() {
        let before = Packages::read("installed a 1\ninstalled b:amd64 2\nconfig-files c 1\n");
        let now = Packages::read("installed a 2\nhalf-configured c 1\nunpacked d 1\nnot-installed e \n");
        assert_eq!(now.new_since(&before), ["c", "d"]);
        assert_eq!(now.lost_since(&before), ["b:amd64"]);
    }

    #[test]
    fn a_downgrade_and_a_removal_are_asked() {
        let text = "The following packages will be DOWNGRADED:\n  notes\n";
        assert_eq!(questions(text, &["old".into()]), ["remove old", "downgrade"]);
        assert!(questions("", &[]).is_empty());
    }

    #[test]
    fn only_the_file_that_was_seen_is_taken() -> Result<()> {
        let dir = tempfile::tempdir()?;
        let path = dir.path().join("x");
        fs::write(&path, "abc")?;
        let take = |sha256: &str, target: &str| super::take(&mut File::open(&path)?, sha256, &dir.path().join(target));
        take("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad", "a")?;
        assert_eq!(fs::read(dir.path().join("a"))?, b"abc");
        let mut read = File::open(&path)?;
        read.read_to_end(&mut Vec::new())?;
        super::take(
            &mut read,
            "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad",
            &dir.path().join("c"),
        )?;
        assert_eq!(reason_of(&take("00", "b").unwrap_err()), "changed");
        Ok(())
    }
}
