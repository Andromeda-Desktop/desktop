//! An `AppImage`'s files on their way from the sandbox, which reads them, to the app store, which writes them down. The
//! store trusts nothing it gets: every path stays inside the folder, and a link is never written through.
//!
//! One entry: kind (`d` folder, `f` file, `l` link, `.` end), permissions (u16), path (u32 length, bytes), what it holds
//! (u64 length, bytes; a link's target, nothing for a folder). Numbers are little-endian. Folders come before what is in
//! them.

use std::collections::HashSet;
use std::ffi::OsStr;
use std::fs::{self, OpenOptions, Permissions};
use std::io::{self, Read, Seek, Write};
use std::os::unix::ffi::OsStrExt;
use std::os::unix::fs::{OpenOptionsExt, PermissionsExt, symlink};
use std::path::{Component, Path, PathBuf};

use anyhow::{Context, Result, bail, ensure};
use backhand::InnerNode;

use crate::appimage;

const MAX_PATH: u32 = 4096;
const MAX_ENTRIES: usize = 500_000;

fn entry(out: &mut impl Write, kind: u8, mode: u16, path: &Path, size: u64) -> io::Result<()> {
    let path = path.as_os_str().as_bytes();
    out.write_all(&[kind])?;
    out.write_all(&mode.to_le_bytes())?;
    out.write_all(&u32::try_from(path.len()).unwrap_or(u32::MAX).to_le_bytes())?;
    out.write_all(path)?;
    out.write_all(&size.to_le_bytes())
}

/// Sends every file of the `AppImage`.
pub fn send<F: Read + Seek + Send>(file: &mut F, out: &mut impl Write) -> Result<()> {
    let start = appimage::payload(file)?;
    let image = appimage::open(file, start)?;
    for node in image.files() {
        let path = node.fullpath.strip_prefix("/")?;
        if path.as_os_str().is_empty() {
            continue;
        }
        let mode = node.header.permissions;
        match &node.inner {
            InnerNode::Dir(_) => entry(out, b'd', mode, path, 0)?,
            InnerNode::File(file) => {
                let size = file.file_len() as u64;
                entry(out, b'f', mode, path, size)?;
                let sent = io::copy(&mut image.reader(file), out)?;
                ensure!(sent == size, "{}: {sent} of {size} bytes", path.display());
            }
            InnerNode::Symlink(link) => {
                let target = link.link.as_os_str().as_bytes();
                entry(out, b'l', mode, path, target.len() as u64)?;
                out.write_all(target)?;
            }
            // Devices and pipes have no place in an app.
            _ => {}
        }
    }
    entry(out, b'.', 0, Path::new(""), 0)?;
    Ok(out.flush()?)
}

fn number<const N: usize>(from: &mut impl Read) -> Result<[u8; N]> {
    let mut bytes = [0; N];
    from.read_exact(&mut bytes).context("the files ended early")?;
    Ok(bytes)
}

/// Writes the files into `folder`, which is empty. `progress` gets the bytes so far; false stops it.
pub fn receive(from: &mut impl Read, folder: &Path, progress: &mut dyn FnMut(u64) -> bool) -> Result<u64> {
    let mut folders: HashSet<PathBuf> = HashSet::from([PathBuf::new()]);
    let mut done = 0_u64;
    for _ in 0..MAX_ENTRIES {
        let [kind] = number(from)?;
        let mode = u16::from_le_bytes(number(from)?);
        let length = u32::from_le_bytes(number(from)?);
        ensure!(length <= MAX_PATH, "a path of {length} bytes");
        let mut path = vec![0; length as usize];
        from.read_exact(&mut path)?;
        let size = u64::from_le_bytes(number(from)?);
        if kind == b'.' {
            return Ok(done);
        }
        let path = PathBuf::from(OsStr::from_bytes(&path));
        let parts = path.components().all(|part| matches!(part, Component::Normal(_)));
        ensure!(parts && path.file_name().is_some(), "a path that leaves the app's folder: {}", path.display());
        // Only folders made here: so no part of the way is a link.
        let parent = path.parent().unwrap_or(Path::new(""));
        ensure!(folders.contains(parent), "a file before its folder: {}", path.display());
        let target = folder.join(&path);
        match kind {
            b'd' => {
                fs::create_dir(&target)?;
                folders.insert(path);
            }
            b'f' => {
                // Nobody else gets to write, and no special rights.
                let mode = 0o600 | u32::from(mode) & 0o155;
                let file = OpenOptions::new().write(true).create_new(true).mode(mode).open(&target)?;
                let mut file = io::BufWriter::with_capacity(256 * 1024, file);
                let mut part = vec![0; 256 * 1024];
                let mut left = size;
                while left > 0 {
                    let most = part.len().min(usize::try_from(left).unwrap_or(usize::MAX));
                    let got = from.read(&mut part[..most])?;
                    ensure!(got > 0, "the files ended early");
                    file.write_all(&part[..got])?;
                    left -= got as u64;
                    done += got as u64;
                    ensure!(progress(done), "stopped");
                }
                file.flush()?;
                file.get_ref().set_permissions(Permissions::from_mode(mode))?;
            }
            b'l' => {
                ensure!(size <= u64::from(MAX_PATH), "a link of {size} bytes");
                let mut link = vec![0; usize::try_from(size)?];
                from.read_exact(&mut link)?;
                symlink(OsStr::from_bytes(&link), &target)?;
            }
            other => bail!("an unknown entry {other}"),
        }
    }
    bail!("more than {MAX_ENTRIES} files")
}

#[cfg(test)]
mod tests {
    use super::*;

    fn stream(entries: &[(u8, u16, &str, &[u8])]) -> Vec<u8> {
        let mut out = Vec::new();
        for (kind, mode, path, bytes) in entries {
            entry(&mut out, *kind, *mode, Path::new(path), bytes.len() as u64).unwrap();
            out.extend(*bytes);
        }
        entry(&mut out, b'.', 0, Path::new(""), 0).unwrap();
        out
    }

    fn unpack(entries: &[(u8, u16, &str, &[u8])]) -> Result<tempfile::TempDir> {
        let dir = tempfile::tempdir()?;
        receive(&mut &stream(entries)[..], dir.path(), &mut |_| true)?;
        Ok(dir)
    }

    #[test]
    fn files_arrive_with_their_rights_and_no_more() -> Result<()> {
        let dir = unpack(&[
            (b'd', 0o755, "usr", b""),
            (b'f', 0o4777, "usr/run", b"go"),
            (b'l', 0o777, "AppRun", b"usr/run"),
            (b'f', 0o444, "read-only", b""),
        ])?;
        assert_eq!(fs::read(dir.path().join("AppRun"))?, b"go");
        let mode = |name: &str| Ok::<_, io::Error>(fs::metadata(dir.path().join(name))?.permissions().mode() & 0o7777);
        assert_eq!((mode("usr/run")?, mode("read-only")?), (0o755, 0o644));
        Ok(())
    }

    #[test]
    fn nothing_leaves_the_folder() {
        assert!(unpack(&[(b'f', 0o644, "../x", b"")]).is_err());
        assert!(unpack(&[(b'f', 0o644, "/tmp/x", b"")]).is_err());
        assert!(unpack(&[(b'f', 0o644, "a/../../x", b"")]).is_err());
        let through = unpack(&[(b'l', 0o777, "out", b"/tmp"), (b'f', 0o644, "out/x", b"")]);
        assert!(through.is_err(), "a link is no folder");
        assert!(unpack(&[(b'l', 0o777, "a", b"/etc/passwd"), (b'f', 0o644, "a", b"")]).is_err());
    }

    #[test]
    fn a_stop_and_an_early_end_are_errors() {
        let bytes = stream(&[(b'f', 0o644, "a", &[7; 1000])]);
        let dir = tempfile::tempdir().unwrap();
        assert!(receive(&mut &bytes[..500], dir.path(), &mut |_| true).is_err());
        let dir = tempfile::tempdir().unwrap();
        assert!(receive(&mut &bytes[..], dir.path(), &mut |_| false).is_err());
    }
}
