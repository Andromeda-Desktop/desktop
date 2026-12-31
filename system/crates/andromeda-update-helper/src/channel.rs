use std::fs::{self, File};
use std::io::{self, Write};
use std::os::unix::fs::{MetadataExt, PermissionsExt, fchown};
use std::path::{Component, Path};

use andromeda_rt::proxy::Relay;
use andromeda_update::repo::{self, Change, Channel, Source};
use anyhow::{Context, Result, bail, ensure};

fn check_stable(pacman: bool, target: &str, relay: Option<&Relay>) -> Result<()> {
    let mut key = tempfile::NamedTempFile::new()?;
    key.write_all(include_bytes!("../../../../andromeda-release.asc"))?;
    let mut cmd = std::process::Command::new("/usr/bin/bash");
    // Like apt-get and pacman, tools come from the service's PATH, never the D-Bus caller's.
    let path = std::env::var_os("PATH").unwrap_or_else(|| "/usr/bin:/bin".into());
    cmd.env_clear().env("PATH", path);
    // A service-configured proxy takes precedence over the person's relay. Relay::variables
    // also assumes any administrator-configured direct hosts remain in the environment.
    for name in
        ["http_proxy", "HTTP_PROXY", "https_proxy", "HTTPS_PROXY", "all_proxy", "ALL_PROXY", "no_proxy", "NO_PROXY"]
    {
        if let Some(value) = std::env::var_os(name) {
            cmd.env(name, value);
        }
    }
    if let Some(relay) = relay {
        relay.listening().context("the proxy relay")?;
        cmd.envs(relay.variables());
    }
    let result = cmd
        .args(["--noprofile", "--norc", "-c", include_str!("../../../../install.sh"), "andromeda-install"])
        .args(["--check-stable-index", if pacman { "arch" } else { "apt" }, target])
        .arg(key.path())
        .stdin(std::process::Stdio::null())
        .status()
        .context("start Stable index verification")?;
    ensure!(result.success(), "Stable package index unavailable or unverified; update source unchanged");
    Ok(())
}

pub fn set(channel: Channel, relay: Option<&Relay>) -> Result<bool> {
    let _lock = crate::transaction::package_lock()?;
    rewrite(Path::new(repo::source_path()), cfg!(feature = "arch"), channel, |pacman, url| {
        check_stable(pacman, url, relay)
    })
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

fn rewrite(
    path: &Path,
    pacman: bool,
    channel: Channel,
    check: impl FnOnce(bool, &'static str) -> Result<()>,
) -> Result<bool> {
    let source = Source::read(path, pacman, |path| {
        trusted_file(path)?;
        fs::read(path)
    });
    let source = match source {
        Ok(Some(source)) => source,
        Ok(None) => bail!("the Andromeda update source is not managed"),
        Err(e) => return Err(e).context("read the Andromeda update source"),
    };
    let Some(Change { target, path, before, after }) = source.replace(channel) else { return Ok(false) };
    if channel == Channel::Stable {
        check(pacman, target)?;
    }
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
        assert!(rewrite(&conf, true, Channel::Stable, |_, _| Ok(()))?);
        let after = fs::metadata(&include)?;
        assert_ne!(before.ino(), after.ino());
        assert_eq!((before.uid(), before.gid(), before.mode()), (after.uid(), after.gid(), after.mode()));
        assert_eq!(fs::read_to_string(&conf)?, original);
        assert_eq!(fs::read_to_string(&include)?, included.replace(EARLY, STABLE));
        assert!(!rewrite(&conf, true, Channel::Stable, |_, _| panic!("already stable"))?);
        assert_eq!(fs::metadata(&include)?.ino(), after.ino());
        Ok(())
    }

    #[test]
    fn missing_stable_never_changes_the_source_and_early_recovery_needs_no_network() -> Result<()> {
        let dir = tempfile::tempdir()?;
        let path = dir.path().join("andromeda.list");
        let early = "https://github.com/Andromeda-Desktop/desktop/releases/download/debian";
        let stable = "https://github.com/Andromeda-Desktop/desktop/releases/download/stable-debian";
        let text = format!("deb [signed-by=/etc/apt/keyrings/andromeda.asc] {early}/ ./ # keep\n");
        fs::write(&path, &text)?;
        let ino = fs::metadata(&path)?.ino();
        let result = rewrite(&path, false, Channel::Stable, |pacman, url| {
            assert!(!pacman);
            assert_eq!(url, stable);
            bail!("index missing")
        });
        assert!(result.is_err());
        assert_eq!(fs::metadata(&path)?.ino(), ino);
        assert_eq!(fs::read_to_string(&path)?, text);
        assert!(rewrite(&path, false, Channel::Stable, |_, _| Ok(()))?);
        assert!(rewrite(&path, false, Channel::Early, |_, _| panic!("no probe for Early"))?);
        assert_eq!(fs::read_to_string(&path)?, text);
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
            assert!(rewrite(&conf, true, Channel::Stable, |_, _| panic!("no probe")).is_err());
            assert_eq!(fs::read_to_string(&conf)?, text);
        }
        let apt = dir.path().join("real.list");
        let link = dir.path().join("andromeda.list");
        let text = format!("# source\r\ndeb [signed-by=/key.asc] {EARLY} ./ # keep\r\n");
        fs::write(&apt, &text)?;
        std::os::unix::fs::symlink(&apt, &link)?;
        assert!(rewrite(&link, false, Channel::Stable, |_, _| panic!("no probe")).is_err());
        assert!(fs::symlink_metadata(&link)?.is_symlink());
        assert_eq!(fs::read_to_string(&apt)?, text);
        assert!(rewrite(&apt, false, Channel::Stable, |_, _| Ok(()))?);
        assert_eq!(fs::read_to_string(&apt)?, text.replace(EARLY, STABLE));
        Ok(())
    }
}
