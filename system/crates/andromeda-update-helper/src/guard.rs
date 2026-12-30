//! Commit guards. A commit starts only with the boot partitions mounted; a journal holds its targets from its first
//! change until the helper sees it end, so a commit cut off by a crash or power loss is repaired by the next helper
//! run.

use std::fs::{self, File};
use std::io::{ErrorKind, Write};
use std::path::{Path, PathBuf};

use anyhow::{Context, Result, bail};

pub const JOURNAL: &str = "interrupted";
/// The journal of a commit that has not changed anything yet: it may still download.
const PENDING: &str = "interrupted.new";

#[cfg(any(feature = "dnf", feature = "zypper"))]
pub fn lock(state_dir: &Path) -> Result<File> {
    use rustix::fs::{FlockOperation, flock};
    fs::create_dir_all(state_dir)?;
    let file = File::options().write(true).create(true).truncate(false).open(state_dir.join("transaction.lock"))?;
    flock(&file, FlockOperation::NonBlockingLockExclusive)
        .map_err(|e| crate::apps::Stop::error("busy", format!("could not lock the RPM update journal: {e}")))?;
    Ok(file)
}

/// Fails when an fstab mount at /boot, /efi or below them is not mounted: package hooks would write the kernel and
/// initramfs into the empty directory under it, and the next boot would load the old ones.
pub fn boot_mounted() -> Result<()> {
    let fstab = match fs::read_to_string("/etc/fstab") {
        Err(e) if e.kind() == ErrorKind::NotFound => String::new(),
        other => other.context("/etc/fstab")?,
    };
    let points = boot_points(&fstab);
    for point in &points {
        // Opens an x-systemd.automount mount.
        let _ = fs::read_dir(point);
    }
    let missing = unmounted(&points, &fs::read_to_string("/proc/self/mountinfo")?);
    if !missing.is_empty() {
        bail!("{} is not mounted: mount it, then update again", missing.join(", "));
    }
    Ok(())
}

fn boot_points(fstab: &str) -> Vec<String> {
    let under = |p: &str, top: &str| p == top || p.strip_prefix(top).is_some_and(|rest| rest.starts_with('/'));
    fstab
        .lines()
        .map(str::split_whitespace)
        .filter_map(|mut f| Some((f.next()?, f.next()?, f.next()?, f.next()?)))
        .filter(|(spec, point, _, opts)| {
            !spec.starts_with('#')
                && (under(point, "/boot") || under(point, "/efi"))
                && !opts.split(',').any(|o| o == "noauto")
        })
        .map(|(_, point, _, _)| point.to_owned())
        .collect()
}

fn unmounted(points: &[String], mountinfo: &str) -> Vec<String> {
    let mounted: Vec<&str> = mountinfo.lines().filter_map(|l| l.split(' ').nth(4)).collect();
    points.iter().filter(|p| !mounted.contains(&p.as_str())).cloned().collect()
}

/// The journal of a commit that is about to run; `recover` repairs the commit only after `start`.
#[must_use]
pub struct Journal(PathBuf);

impl Journal {
    /// The commit took pacman's lock after `begin`. `recover` takes only an older lock for the commit's own.
    #[cfg(feature = "arch")]
    pub fn locked(&self) -> Result<()> {
        let file = File::options().write(true).open(self.0.join(PENDING))?;
        file.set_modified(std::time::SystemTime::now())?;
        file.sync_all()?;
        Ok(())
    }

    /// Called right before the first change, durable before it returns.
    pub fn start(&self) -> Result<()> {
        fs::rename(self.0.join(PENDING), self.0.join(JOURNAL))?;
        File::open(&self.0)?.sync_all()?;
        Ok(())
    }

    #[cfg(any(feature = "dnf", feature = "zypper"))]
    pub fn start_time(&self) -> Result<std::time::SystemTime> {
        let since = fs::metadata(self.0.join(PENDING))?.modified()?;
        self.start()?;
        Ok(since)
    }
}

/// Written right before the commit, durable before it returns. The journal of an earlier commit stays until `start`.
pub fn begin(state_dir: &Path, targets: &[String]) -> Result<Journal> {
    let mut file = File::create(state_dir.join(PENDING))?;
    for target in targets {
        writeln!(file, "{target}")?;
    }
    file.sync_all()?;
    File::open(state_dir)?.sync_all()?;
    Ok(Journal(state_dir.to_owned()))
}

/// The helper saw the commit succeed: nothing to repair.
pub fn end(state_dir: &Path) {
    let _ = fs::remove_file(state_dir.join(PENDING));
    let _ = fs::remove_file(state_dir.join(JOURNAL));
}

/// A commit that failed after its first change may have left packages unpacked or half configured, so its journal stays
/// for `recover`. One that failed before (a download, a full disk, a file conflict) leaves nothing to repair.
pub fn settle(state_dir: &Path, done: bool) {
    if done {
        end(state_dir);
    } else {
        let _ = fs::remove_file(state_dir.join(PENDING));
    }
}

/// The targets of the commit to repair.
pub fn targets(state_dir: &Path) -> std::io::Result<Vec<String>> {
    Ok(fs::read_to_string(state_dir.join(JOURNAL))?.lines().map(str::to_owned).collect())
}

/// Repairs a commit the helper did not see end; a failed repair keeps the journal for the next run. So does one that
/// stops at questions the user has not `accepted` yet: it returns them.
pub fn recover(state_dir: &Path, accepted: &[String]) -> Result<Vec<String>> {
    // A commit cut off before its first change left at most libalpm's lock and its copy of the databases.
    #[cfg(feature = "arch")]
    {
        let pending = state_dir.join(PENDING);
        if let Ok(since) = fs::metadata(&pending).and_then(|m| m.modified()) {
            log::warn!("the last update was cut off before it changed a package");
            crate::transaction::unlock(since)?;
            fs::remove_file(&pending)?;
        }
    }
    let targets = match targets(state_dir) {
        Err(e) if e.kind() == ErrorKind::NotFound => {
            #[cfg(feature = "arch")]
            crate::transaction::clear_cut_off()?;
            return Ok(Vec::new());
        }
        targets => targets?,
    };
    let since = fs::metadata(state_dir.join(JOURNAL))?.modified()?;
    log::warn!("repairing an interrupted update of {} packages", targets.len());
    boot_mounted()?;
    let questions =
        crate::transaction::repair(&targets, since, accepted).context("repair of the interrupted update")?;
    if questions.is_empty() {
        end(state_dir);
    }
    Ok(questions)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn finds_unmounted_boot_partitions() {
        let fstab = "UUID=A / ext4 defaults 0 1\nUUID=B /boot vfat umask=0077 0 2\nUUID=C /boot/efi vfat defaults 0 2\n\
                     UUID=D /efi vfat noauto 0 2\n#UUID=E /boot2 vfat defaults 0 2\nUUID=F /bootx vfat defaults 0 2\n";
        let points = boot_points(fstab);
        assert_eq!(points, ["/boot", "/boot/efi"]);
        let mountinfo = "22 1 259:7 / / rw - ext4 /dev/nvme0n1p7 rw\n30 22 259:1 / /boot/efi rw - vfat /dev/x rw\n";
        assert_eq!(unmounted(&points, mountinfo), ["/boot"]);
    }

    #[test]
    fn only_a_successful_commit_clears_the_journal() {
        let dir = tempfile::tempdir().unwrap();
        begin(dir.path(), &["apt 3.2.1".to_owned()]).unwrap().start().unwrap();
        settle(dir.path(), false);
        assert_eq!(targets(dir.path()).unwrap(), ["apt 3.2.1"]);
        settle(dir.path(), true);
        assert!(!dir.path().join(JOURNAL).exists());
    }

    #[test]
    fn a_commit_that_never_started_leaves_only_the_journal_that_was_there() {
        let dir = tempfile::tempdir().unwrap();
        let _ = begin(dir.path(), &["linux 2-1".to_owned()]).unwrap();
        assert!(!dir.path().join(JOURNAL).exists());
        settle(dir.path(), false);
        assert_eq!(fs::read_dir(dir.path()).unwrap().count(), 0);

        begin(dir.path(), &["linux 2-1".to_owned()]).unwrap().start().unwrap();
        let _ = begin(dir.path(), &["linux 3-1".to_owned()]).unwrap();
        settle(dir.path(), false);
        assert_eq!(targets(dir.path()).unwrap(), ["linux 2-1"]);
    }
}
