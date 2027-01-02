//! Screenshots from Flathub, kept on disk. Only Flathub's own servers are asked, and only files that start like a
//! picture are kept: a window decodes what this returns.

use std::fs;
use std::io::Write;
use std::path::{Path, PathBuf};
use std::sync::OnceLock;
use std::time::{Duration, SystemTime};

use andromeda_rt::proxy;
use anyhow::{Context, Result, bail};

use crate::web;

const HOST: &str = "https://dl.flathub.org/";
const TIMEOUT: Duration = Duration::from_secs(30);
const MAX_PICTURE: u64 = 12 * 1024 * 1024;
/// The oldest go first when all pictures together pass this.
const MAX_CACHE: u64 = 200 * 1024 * 1024;

/// ~/.cache/andromeda/store
pub fn folder() -> PathBuf {
    let home = || PathBuf::from(std::env::var_os("HOME").unwrap_or_default()).join(".cache");
    let cache = std::env::var_os("XDG_CACHE_HOME").map(PathBuf::from).filter(|p| p.is_absolute());
    cache.unwrap_or_else(home).join("andromeda/store")
}

/// The tests serve pictures from this computer (see `flatpak::Flathub`).
fn allowed(address: &str) -> bool {
    address.starts_with(HOST)
        || (std::env::var_os("ANDROMEDA_STORE_REPO_FILE").is_some() && address.starts_with("http://127.0.0.1:"))
}

fn is_picture(bytes: &[u8]) -> bool {
    bytes.starts_with(b"\x89PNG\r\n\x1a\n")
        || bytes.starts_with(b"\xff\xd8\xff")
        || (bytes.starts_with(b"RIFF") && bytes.get(8..12) == Some(b"WEBP"))
}

/// FNV-1a, twice with different starts: a file name, not a secret. An address and its file belong together for good,
/// because Flathub puts a hash of the picture into its address.
fn name(address: &str) -> String {
    let hash = |start: u64| address.bytes().fold(start, |h, b| (h ^ u64::from(b)).wrapping_mul(0x0100_0000_01b3));
    format!("{:016x}{:016x}", hash(0xcbf2_9ce4_8422_2325), hash(0x6c62_272e_07bb_0142))
}

fn agent() -> &'static ureq::Agent {
    static AGENT: OnceLock<ureq::Agent> = OnceLock::new();
    // No redirect leaves Flathub.
    AGENT.get_or_init(|| web::agent(TIMEOUT, 0))
}

/// The file of the picture at `address`, fetched when it is not on disk yet. Blocking.
pub fn picture(folder: &Path, address: &str, catalogued: impl Fn(&str) -> bool) -> Result<PathBuf> {
    if !allowed(address) && !catalogued(address) {
        bail!("not a picture of Flathub or F-Droid: {address}");
    }
    let file = folder.join(name(address));
    if file.is_file() {
        // The clean-up goes by age.
        let _ = fs::File::open(&file).and_then(|f| f.set_modified(SystemTime::now()));
        return Ok(file);
    }
    let get = proxy::follow(agent().get(address));
    let mut answer = get.and_then(ureq::RequestBuilder::call).with_context(|| address.to_owned())?;
    let bytes = answer.body_mut().with_config().limit(MAX_PICTURE).read_to_vec().with_context(|| address.to_owned())?;
    if !is_picture(&bytes) {
        bail!("{address} is not a picture");
    }
    keep(folder, &file, &bytes)?;
    Ok(file)
}

fn keep(folder: &Path, file: &Path, bytes: &[u8]) -> Result<()> {
    fs::create_dir_all(folder).with_context(|| folder.display().to_string())?;
    make_room(folder, u64::try_from(bytes.len()).unwrap_or(u64::MAX), MAX_CACHE);
    // Whole or not at all: a window may read the file while a second one fetches it.
    let mut part = tempfile::NamedTempFile::new_in(folder).with_context(|| folder.display().to_string())?;
    part.write_all(bytes)?;
    part.persist(file)?;
    Ok(())
}

/// Deletes the oldest pictures until `wanted` more bytes fit under `max`.
fn make_room(folder: &Path, wanted: u64, max: u64) {
    let Ok(entries) = fs::read_dir(folder) else { return };
    let mut files: Vec<(SystemTime, u64, PathBuf)> = entries
        .flatten()
        .filter_map(|e| {
            let meta = e.metadata().ok().filter(fs::Metadata::is_file)?;
            Some((meta.modified().ok()?, meta.len(), e.path()))
        })
        .collect();
    let mut total: u64 = files.iter().map(|(_, size, _)| size).sum();
    files.sort();
    for (_, size, path) in files {
        if total.saturating_add(wanted) <= max {
            return;
        }
        if fs::remove_file(&path).is_ok() {
            total -= size;
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn only_flathubs_pictures_are_fetched() {
        assert!(allowed("https://dl.flathub.org/media/org/a.png"));
        for address in ["http://dl.flathub.org/a.png", "https://dl.flathub.org.evil.org/a", "file:///etc/passwd", ""] {
            assert!(!allowed(address), "{address}");
            assert!(picture(Path::new("/nowhere"), address, |_| false).is_err());
        }
        assert!(
            is_picture(b"\x89PNG\r\n\x1a\n...") && is_picture(b"RIFF....WEBPVP8 ") && is_picture(b"\xff\xd8\xff\xe0")
        );
        assert!(!is_picture(b"<svg onload=") && !is_picture(b"RIFF") && !is_picture(b""));
        assert_ne!(name("https://a"), name("https://b"));
    }

    #[test]
    fn the_oldest_pictures_make_room() -> Result<()> {
        let tmp = tempfile::tempdir()?;
        let now = SystemTime::now();
        for (at, file) in ["old", "middle", "new"].into_iter().enumerate() {
            let path = tmp.path().join(file);
            fs::write(&path, [0; 100])?;
            let age = Duration::from_secs(300 - 100 * u64::try_from(at)?);
            fs::File::options().write(true).open(&path)?.set_modified(now - age)?;
        }
        make_room(tmp.path(), 50, 260);
        let left = |file: &str| tmp.path().join(file).exists();
        assert!(!left("old") && left("middle") && left("new"));
        keep(tmp.path(), &tmp.path().join("one"), b"x")?;
        assert_eq!(fs::read(tmp.path().join("one"))?, b"x");
        Ok(())
    }
}
