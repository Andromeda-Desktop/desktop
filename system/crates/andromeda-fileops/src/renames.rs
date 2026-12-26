//! The plan of a batch rename: on disk while the items have hidden temporary names, so the next start gives them their
//! old names back when the process or the computer stops half way.

use std::ffi::OsStr;
use std::fs::{self, File};
use std::io::{self, Write};
use std::os::unix::ffi::OsStrExt;
use std::path::{Path, PathBuf};
use std::time::{SystemTime, UNIX_EPOCH};

use rustix::fs::{CWD, RenameFlags, renameat_with};

pub const TEMP_PREFIX: &str = ".andromeda-rename-";

pub fn folder() -> Option<PathBuf> {
    let absolute = |name| std::env::var_os(name).map(PathBuf::from).filter(|path| path.is_absolute());
    let state = absolute("XDG_STATE_HOME").or_else(|| Some(absolute("HOME")?.join(".local/state")))?;
    Some(state.join("andromeda/renames"))
}

/// Writes the pairs (temporary name, old name), and returns when the disk holds them.
pub fn write<'a>(folder: &Path, pairs: impl Iterator<Item = (PathBuf, &'a Path)>) -> io::Result<PathBuf> {
    fs::create_dir_all(folder)?;
    let now = SystemTime::now().duration_since(UNIX_EPOCH).unwrap_or_default().as_nanos();
    let path = folder.join(format!("{}-{now}", std::process::id()));
    let mut text = Vec::new();
    for (temp, old) in pairs {
        for name in [temp.as_os_str(), old.as_os_str()] {
            text.extend_from_slice(name.as_bytes());
            text.push(0);
        }
    }
    let mut file = File::options().write(true).create_new(true).open(&path)?;
    let written = file.write_all(&text).and_then(|()| file.sync_all()).and_then(|()| File::open(folder)?.sync_all());
    if let Err(e) = written {
        let _ = fs::remove_file(&path);
        return Err(e);
    }
    Ok(path)
}

/// Gives every item that still has a temporary name its old one back. A plan stays while an item is out of reach, as
/// on a drive that is not there.
pub fn recover(folder: &Path) {
    let Ok(plans) = fs::read_dir(folder) else { return };
    for plan in plans.flatten() {
        let Ok(text) = fs::read(plan.path()) else { continue };
        let names: Vec<&Path> = text.split(|b| *b == 0).map(|name| Path::new(OsStr::from_bytes(name))).collect();
        let mut done = true;
        for &[temp, old] in names.as_chunks::<2>().0 {
            let ours = temp.file_name().is_some_and(|name| name.as_bytes().starts_with(TEMP_PREFIX.as_bytes()));
            if !ours || !old.is_absolute() {
                continue;
            }
            if fs::symlink_metadata(temp).is_err() {
                done &= temp.parent().is_some_and(Path::is_dir);
                continue;
            }
            let target = if fs::symlink_metadata(old).is_ok() { crate::ops::free_name(old) } else { old.to_path_buf() };
            match renameat_with(CWD, temp, CWD, &target, RenameFlags::NOREPLACE) {
                Ok(()) => log::warn!("a rename was cut off: {} has its old name again", target.display()),
                Err(e) => {
                    log::warn!("a rename was cut off: {} stays: {e}", temp.display());
                    done = false;
                }
            }
        }
        if done {
            let _ = fs::remove_file(plan.path());
        }
    }
}

#[cfg(test)]
#[allow(clippy::expect_used)]
mod tests {
    use super::*;

    #[test]
    fn items_of_a_rename_that_was_cut_off_get_their_names_back() {
        let root = tempfile::tempdir().expect("tmp");
        let (plans, dir) = (root.path().join("plans"), root.path().join("d"));
        fs::create_dir(&dir).expect("mkdir");
        let temp = |i: u32| dir.join(format!("{TEMP_PREFIX}1-{i}"));
        let [a, b, c, away] =
            [dir.join("a.txt"), dir.join("b.txt"), dir.join("c.txt"), root.path().join("stick/e.txt")];
        let there = [(temp(0), a.as_path()), (temp(1), &b), (temp(2), &c)];
        write(&plans, there.into_iter()).expect("plan");
        write(&plans, [(root.path().join("stick").join(format!("{TEMP_PREFIX}1-0")), away.as_path())].into_iter())
            .expect("plan");
        // a has its temporary name, b too but somebody took its old one, c has its new name already.
        fs::write(temp(0), "a").expect("write");
        fs::write(temp(1), "b").expect("write");
        fs::write(&b, "other").expect("write");
        fs::write(dir.join("new c.txt"), "c").expect("write");
        recover(&plans);
        let read = |name: &str| fs::read_to_string(dir.join(name)).unwrap_or_default();
        assert_eq!([read("a.txt"), read("b.txt"), read("b (copy).txt"), read("new c.txt")], ["a", "other", "b", "c"]);
        assert_eq!(fs::read_dir(&dir).expect("dir").count(), 4);
        assert_eq!(fs::read_dir(&plans).expect("plans").count(), 1, "the plan of the stick waits for it");
    }
}
