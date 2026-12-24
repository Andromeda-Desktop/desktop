//! An app's own files, ~/.var/app/<id>: deleted only when the person asked for it, after the app itself is gone.

use std::fs;
use std::io::ErrorKind;
use std::path::Path;

use anyhow::{Context, Result, bail};

use crate::catalogue::valid_id;

/// Deletes `apps`/`id` and everything in it. Blocking. A link is never followed: only the link's target knows what
/// else lives there.
pub fn delete(apps: &Path, id: &str) -> Result<()> {
    if !valid_id(id) {
        bail!("not an app id: {id:?}");
    }
    let dir = apps.join(id);
    let kind = match fs::symlink_metadata(&dir) {
        Ok(meta) => meta.file_type(),
        Err(e) if e.kind() == ErrorKind::NotFound => return Ok(()),
        Err(e) => return Err(e).with_context(|| dir.display().to_string()),
    };
    if !kind.is_dir() {
        bail!("{} is not a folder", dir.display());
    }
    fs::remove_dir_all(&dir).with_context(|| dir.display().to_string())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn only_the_apps_own_folder_goes() -> Result<()> {
        let tmp = tempfile::tempdir()?;
        let (apps, outside) = (tmp.path().join("app"), tmp.path().join("outside"));
        fs::create_dir_all(apps.join("org.a.A/data"))?;
        fs::create_dir_all(apps.join("org.b.B"))?;
        fs::create_dir_all(&outside)?;
        fs::write(outside.join("keep"), "x")?;
        std::os::unix::fs::symlink(&outside, apps.join("org.a.A/data/link"))?;
        std::os::unix::fs::symlink(&outside, apps.join("org.c.C"))?;

        delete(&apps, "org.a.A")?;
        assert!(!apps.join("org.a.A").exists() && apps.join("org.b.B").exists() && outside.join("keep").exists());
        assert!(delete(&apps, "org.c.C").is_err(), "the folder itself is a link");
        assert!(delete(&apps, "../outside").is_err() && delete(&apps, "..").is_err());
        assert!(outside.join("keep").exists());
        delete(&apps, "org.never.Installed")
    }
}
