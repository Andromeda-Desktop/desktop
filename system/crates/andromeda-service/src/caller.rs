//! Only Andromeda's own programs may use these services: one is a microphone, one reads what is on the screen. The
//! programs are told by their binary, as the compositor's `client_trust` does: hygiene, not a boundary against code
//! of the same user.

use anyhow::{Result, ensure};
use std::os::unix::fs::MetadataExt;
use std::path::{Path, PathBuf};
use zbus::Connection;
use zbus::message::Header;
use zbus::names::OwnedUniqueName;

const PROGRAMS: &str = "/usr/bin";
const HELPERS: &str = "/usr/lib/andromeda";

/// Whether `exe` is installed by Andromeda, or was trusted on the command line for a dev or test run; a trusted path
/// ending in `/` covers what is under it.
fn ours(exe: &Path, trusted: &[PathBuf]) -> bool {
    let installed = exe.starts_with(HELPERS)
        || exe.parent() == Some(Path::new(PROGRAMS))
            && exe
                .file_name()
                .and_then(|n| n.to_str())
                .is_some_and(|name| name == "andromeda" || name.starts_with("andromeda-"));
    installed
        || trusted.iter().any(|path| {
            if path.as_os_str().as_encoded_bytes().ends_with(b"/") { exe.starts_with(path) } else { exe == path }
        })
}

/// Whether `exe`, read from `process`'s /proc folder, is that file here too. A container or sandbox chooses what lies at
/// a path inside it, so a process with mounts of its own counts only when it runs the very file seen here.
fn same_binary(process: &Path, exe: &Path) -> bool {
    let id = |path: &Path| std::fs::metadata(path).ok().map(|meta| (meta.dev(), meta.ino()));
    let same = |theirs: &Path, ours: &Path| id(theirs).is_some_and(|theirs| Some(theirs) == id(ours));
    same(&process.join("ns/mnt"), Path::new("/proc/self/ns/mnt")) || same(&process.join("exe"), exe)
}

/// The binary of the caller, when it runs as this user and as long as it was looked up.
async fn binary(conn: &Connection, header: &Header<'_>) -> Result<PathBuf> {
    let caller = andromeda_rt::bus::caller(conn, header).await?;
    ensure!(caller.uid == rustix::process::getuid().as_raw(), "uid {}", caller.uid);
    let process = PathBuf::from(format!("/proc/{}", caller.pid));
    let exe = tokio::fs::read_link(process.join("exe")).await?;
    // A program that was updated while it runs.
    let updated = exe.to_str().and_then(|exe| exe.strip_suffix(" (deleted)")).map(PathBuf::from);
    let exe = updated.unwrap_or(exe);
    ensure!(same_binary(&process, &exe), "{} is a file of that program's own mounts", exe.display());
    // Still running after the lookups, so the binary was this caller's.
    ensure!(caller.alive(), "process {} is gone", caller.pid);
    Ok(exe)
}

/// The caller's bus name, when it is one of ours.
pub async fn check(conn: &Connection, header: &Header<'_>, trusted: &[PathBuf]) -> Option<OwnedUniqueName> {
    let sender = header.sender()?.to_owned();
    match binary(conn, header).await {
        Ok(exe) if ours(&exe, trusted) => Some(sender.into()),
        Ok(exe) => {
            log::warn!("refused {}", exe.display());
            None
        }
        Err(error) => {
            log::warn!("refused {sender}: {error:#}");
            None
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_program_with_other_mounts_is_known_by_its_file() {
        let own = std::env::current_exe().unwrap();
        assert!(same_binary(Path::new("/proc/self"), &own));
        let dir = tempfile::tempdir().unwrap();
        std::fs::create_dir(dir.path().join("ns")).unwrap();
        std::fs::write(dir.path().join("ns/mnt"), "").unwrap();
        std::os::unix::fs::symlink(&own, dir.path().join("exe")).unwrap();
        assert!(same_binary(dir.path(), &own), "the same file");
        assert!(!same_binary(dir.path(), Path::new("/usr/bin/env")), "another file at the path it says");
        assert!(!same_binary(dir.path(), Path::new("/usr/bin/andromeda-none")));
    }

    #[test]
    fn only_installed_andromeda_programs_and_trusted_builds_are_ours() {
        let trusted = [PathBuf::from("/build/dir/"), PathBuf::from("/build/one")];
        for exe in ["/usr/bin/andromeda", "/usr/bin/andromeda-shell", "/usr/lib/andromeda/andromeda-appd"] {
            assert!(ours(Path::new(exe), &[]), "{exe}");
        }
        for exe in [
            "/usr/bin/python3",
            "/usr/bin/andromeda2",
            "/usr/local/bin/andromeda-shell",
            "/home/user/andromeda-shell",
            "/usr/bin/andromeda-shell/evil",
            "/usr/lib/andromeda-evil/tool",
            "/build/one-more",
        ] {
            assert!(!ours(Path::new(exe), &[]), "{exe}");
        }
        assert!(ours(Path::new("/build/dir/test"), &trusted) && ours(Path::new("/build/one"), &trusted));
        assert!(!ours(Path::new("/build/two"), &trusted));
    }
}
