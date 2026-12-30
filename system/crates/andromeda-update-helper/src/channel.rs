use std::fs::{self, File};
use std::io::{self, Write};
use std::os::unix::fs::{MetadataExt, PermissionsExt, fchown};
use std::path::{Component, Path};

use andromeda_update::repo::{self, Change, Channel, Source};
use anyhow::{Context, Result, bail, ensure};

pub fn set(channel: Channel) -> Result<bool> {
    let _lock = crate::transaction::package_lock()?;
    rewrite(Path::new(repo::source_path()), cfg!(feature = "arch"), channel)
}

fn trusted_file(path: &Path) -> io::Result<fs::Metadata> {
    let denied = || io::Error::new(io::ErrorKind::PermissionDenied, format!("unsafe source path {}", path.display()));
    if !path.is_absolute() || path.components().any(|part| part == Component::ParentDir) {
        return Err(denied());
    }
    let uid = rustix::process::geteuid().as_raw();
    let mut parent = std::path::PathBuf::new();
    for part in path.parent().into_iter().flat_map(Path::components) {
        parent.push(part);
        let meta = fs::symlink_metadata(&parent)?;
        if !meta.is_dir() || ![0, uid].contains(&meta.uid()) || meta.mode() & 0o022 != 0 && meta.mode() & 0o1000 == 0 {
            return Err(denied());
        }
    }
    let meta = fs::symlink_metadata(path)?;
    if !meta.is_file() || meta.uid() != uid || meta.mode() & 0o022 != 0 {
        return Err(denied());
    }
    Ok(meta)
}

fn rewrite(path: &Path, pacman: bool, channel: Channel) -> Result<bool> {
    let source = Source::read(path, pacman, |path| {
        trusted_file(path)?;
        fs::read(path)
    });
    let source = match source {
        Ok(Some(source)) => source,
        Ok(None) => bail!("the Andromeda update source is not managed"),
        Err(e) => return Err(e).context("read the Andromeda update source"),
    };
    let Some(Change { path, before, after }) = source.replace(channel) else { return Ok(false) };
    let meta = trusted_file(&path)?;
    let parent = path.parent().context("source directory")?;
    let dir = File::open(parent)?;
    let mut file = tempfile::NamedTempFile::new_in(parent)?;
    file.write_all(&after)?;
    fchown(file.as_file(), Some(meta.uid()), Some(meta.gid()))?;
    file.as_file().set_permissions(fs::Permissions::from_mode(meta.mode()))?;
    file.as_file().sync_all()?;
    let current = trusted_file(&path)?;
    ensure!(
        current.ino() == meta.ino()
            && current.dev() == meta.dev()
            && current.mode() == meta.mode()
            && current.gid() == meta.gid()
            && fs::read(&path)? == before,
        "the update source changed while it was open"
    );
    file.persist(&path)?;
    if let Err(e) = dir.sync_all() {
        log::warn!("sync {} after changing the update source: {e}", parent.display());
    }
    Ok(true)
}

#[cfg(test)]
mod tests {
    use super::*;

    const EARLY: &str = repo::RELEASES[0];
    const STABLE: &str = repo::RELEASES[1];

    #[test]
    fn edits_the_included_server_and_preserves_every_other_byte() -> Result<()> {
        let dir = tempfile::tempdir()?;
        let conf = dir.path().join("pacman.conf");
        let include = dir.path().join("repo.conf.repo");
        let original = format!(
            "# [andromeda]\r\n[core]\r\nServer = https://core\r\n[andromeda]\r\nSigLevel = Required\r\nInclude = {}/*.conf.repo\r\n",
            dir.path().display()
        );
        let included = format!("# Server = https://old\r\n  Server =  {EARLY}/  # cached\r\n#[extra]\r\n");
        fs::write(&conf, &original)?;
        fs::write(&include, &included)?;
        fs::set_permissions(&include, fs::Permissions::from_mode(0o444))?;
        let before = fs::metadata(&include)?;
        assert!(rewrite(&conf, true, Channel::Stable)?);
        let after = fs::metadata(&include)?;
        assert_ne!(before.ino(), after.ino());
        assert_eq!((before.uid(), before.gid(), before.mode()), (after.uid(), after.gid(), after.mode()));
        assert_eq!(fs::read_to_string(&conf)?, original);
        assert_eq!(fs::read_to_string(&include)?, included.replace(EARLY, STABLE));
        assert!(!rewrite(&conf, true, Channel::Stable)?);
        assert_eq!(fs::metadata(&include)?.ino(), after.ino());
        Ok(())
    }

    #[test]
    fn leaves_commented_ambiguous_and_linked_sources_untouched() -> Result<()> {
        let dir = tempfile::tempdir()?;
        let conf = dir.path().join("pacman.conf");
        for text in [
            format!("#[andromeda]\nServer = {EARLY}\n"),
            format!("[andromeda]\nServer = {EARLY}\nServer = https://mirror\n"),
            format!("[andromeda]\nServer = {EARLY}\nServer = {EARLY}\n"),
        ] {
            fs::write(&conf, &text)?;
            assert!(rewrite(&conf, true, Channel::Stable).is_err());
            assert_eq!(fs::read_to_string(&conf)?, text);
        }
        let apt = dir.path().join("real.list");
        let link = dir.path().join("andromeda.list");
        let text = format!("# source\r\ndeb [signed-by=/key.asc] {EARLY} ./ # keep\r\n");
        fs::write(&apt, &text)?;
        std::os::unix::fs::symlink(&apt, &link)?;
        assert!(rewrite(&link, false, Channel::Stable).is_err());
        assert!(fs::symlink_metadata(&link)?.is_symlink());
        assert_eq!(fs::read_to_string(&apt)?, text);
        assert!(rewrite(&apt, false, Channel::Stable)?);
        assert_eq!(fs::read_to_string(&apt)?, text.replace(EARLY, STABLE));
        Ok(())
    }
}
