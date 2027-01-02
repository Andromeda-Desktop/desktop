//! The Andromeda package repository that install.sh adds: its updates form their own group, and the helper can update
//! them alone.

use std::collections::HashSet;
use std::fs;
use std::io;
use std::ops::Range;
use std::path::Path;
use std::path::PathBuf;

/// The pacman repository name in /etc/pacman.conf.
pub const PACMAN_REPO: &str = "andromeda";
pub const PACMAN_CONF: &str = "/etc/pacman.conf";
/// The apt source file install.sh writes.
pub const APT_SOURCE: &str = "/etc/apt/sources.list.d/andromeda.list";

pub const RELEASES: [&str; 2] = [
    "https://github.com/Andromeda-Desktop/desktop/releases/latest/download",
    "https://github.com/Andromeda-Desktop/desktop/releases/download/stable",
];
const DEBIAN: [&str; 2] = [
    "https://github.com/Andromeda-Desktop/desktop/releases/download/debian",
    "https://github.com/Andromeda-Desktop/desktop/releases/download/stable-debian",
];

#[derive(Clone, Copy, Debug, PartialEq, Eq, serde::Deserialize, serde::Serialize)]
#[serde(rename_all = "lowercase")]
pub enum Channel {
    Early,
    Stable,
}

impl Channel {
    pub fn parse(value: &str) -> Option<Self> {
        match value {
            "early" => Some(Self::Early),
            "stable" => Some(Self::Stable),
            _ => None,
        }
    }

    pub fn name(self) -> &'static str {
        match self {
            Self::Early => "early",
            Self::Stable => "stable",
        }
    }
}

pub const fn source_path() -> &'static str {
    if cfg!(feature = "arch") { PACMAN_CONF } else { APT_SOURCE }
}

pub fn channel() -> Option<Channel> {
    Source::read(Path::new(source_path()), cfg!(feature = "arch"), |path| {
        if !fs::symlink_metadata(path)?.is_file() {
            return Err(io::Error::new(io::ErrorKind::InvalidData, "source is not a regular file"));
        }
        fs::read(path)
    })
    .ok()
    .flatten()
    .map(|s| s.channel)
}

struct Line {
    path: PathBuf,
    bytes: Vec<u8>,
    url: Range<usize>,
}

pub struct Source {
    line: Line,
    pair: [&'static str; 2],
    pub channel: Channel,
}

pub struct Change {
    /// Canonical target, selected from the recognized release pair (not arbitrary source text).
    pub target: &'static str,
    pub path: PathBuf,
    pub before: Vec<u8>,
    pub after: Vec<u8>,
}

impl Source {
    pub fn read(path: &Path, pacman: bool, read: impl Fn(&Path) -> io::Result<Vec<u8>>) -> io::Result<Option<Self>> {
        let mut lines = Vec::new();
        if pacman {
            pacman_lines(path, &read, &mut false, &mut lines, &mut Vec::new())?;
        } else {
            let bytes = read(path)?;
            for line in config_lines(&bytes) {
                let line = line?;
                if line.split_ascii_whitespace().next() == Some("deb") {
                    let Some(url) = deb_url(line) else { return Ok(None) };
                    lines.push(source_line(path, &bytes, url));
                }
            }
        }
        let Ok([line]) = <[Line; 1]>::try_from(lines) else { return Ok(None) };
        let url = line.bytes[line.url.clone()].strip_suffix(b"/").unwrap_or(&line.bytes[line.url.clone()]);
        for pair in [RELEASES, DEBIAN].into_iter().take(if pacman { 1 } else { 2 }) {
            let channel = if url == pair[0].as_bytes() {
                Channel::Early
            } else if url == pair[1].as_bytes() {
                Channel::Stable
            } else {
                continue;
            };
            return Ok(Some(Self { line, pair, channel }));
        }
        Ok(None)
    }

    pub fn replace(mut self, channel: Channel) -> Option<Change> {
        if channel == self.channel {
            return None;
        }
        let index = match channel {
            Channel::Early => 0,
            Channel::Stable => 1,
        };
        if self.line.bytes[self.line.url.end - 1] == b'/' {
            self.line.url.end -= 1;
        }
        let mut after = self.line.bytes.clone();
        after.splice(self.line.url, self.pair[index].bytes());
        Some(Change { target: self.pair[index], path: self.line.path, before: self.line.bytes, after })
    }
}

fn config_lines(bytes: &[u8]) -> impl Iterator<Item = io::Result<&str>> {
    bytes.split(|b| *b == b'\n').map(|raw| {
        let code = raw.split(|b| *b == b'#').next().unwrap_or_default();
        std::str::from_utf8(code).map_err(io::Error::other)
    })
}

fn source_line(path: &Path, bytes: &[u8], url: &str) -> Line {
    let offset = url.as_ptr() as usize - bytes.as_ptr() as usize;
    Line { path: path.to_owned(), bytes: bytes.to_vec(), url: offset..offset + url.len() }
}

fn pacman_lines(
    path: &Path,
    read: &impl Fn(&Path) -> io::Result<Vec<u8>>,
    andromeda: &mut bool,
    lines: &mut Vec<Line>,
    stack: &mut Vec<PathBuf>,
) -> io::Result<()> {
    if stack.len() == 32 || stack.iter().any(|file| file == path) {
        return Err(io::Error::new(io::ErrorKind::InvalidData, "recursive pacman Include"));
    }
    stack.push(path.to_owned());
    let bytes = read(path)?;
    for code in config_lines(&bytes) {
        let line = code?.trim();
        if let Some(section) = line.strip_prefix('[').and_then(|s| s.strip_suffix(']')) {
            *andromeda = section == PACMAN_REPO;
        } else if let Some((key, value)) = line.split_once('=') {
            let value = value.trim();
            match key.trim_end() {
                "Server" if *andromeda => {
                    lines.push(source_line(path, &bytes, value));
                }
                "Include" => {
                    let paths = glob::glob(value).map_err(io::Error::other)?;
                    for included in paths {
                        pacman_lines(&included.map_err(io::Error::other)?, read, andromeda, lines, stack)?;
                    }
                }
                _ => {}
            }
        }
    }
    stack.pop();
    Ok(())
}

fn deb_url(line: &str) -> Option<&str> {
    let rest = line.trim_start().strip_prefix("deb")?;
    if !rest.starts_with(char::is_whitespace) {
        return None;
    }
    let rest = rest.trim_start();
    let rest = if rest.starts_with('[') { rest.split_once(']')?.1 } else { rest };
    rest.split_ascii_whitespace().next()
}

/// The lists file name apt gives the flat repository on a `deb [options] URL ./` line: scheme dropped, `/` as `_`.
pub fn apt_packages_file(source_line: &str) -> Option<String> {
    let url = deb_url(source_line)?;
    let path = url.split_once("://")?.1.trim_end_matches('/');
    Some(format!("{}_._Packages", path.replace('/', "_")))
}

/// `Package:` names in an apt Packages index.
pub fn apt_package_names(index: &str) -> HashSet<String> {
    index.lines().filter_map(|l| l.strip_prefix("Package: ")).map(|n| n.trim().to_owned()).collect()
}

/// Package names the Andromeda apt source offers, read from the lists directory; empty without the source.
pub fn apt_names(lists: &Path) -> HashSet<String> {
    apt_index(lists).map(|t| apt_package_names(&t)).unwrap_or_default()
}

pub fn apt_index(lists: &Path) -> io::Result<String> {
    let source = fs::read_to_string(APT_SOURCE)?;
    let file = source
        .lines()
        .find_map(apt_packages_file)
        .ok_or_else(|| io::Error::new(io::ErrorKind::NotFound, APT_SOURCE))?;
    match fs::read_to_string(lists.join(&file)) {
        Err(e) if e.kind() == io::ErrorKind::NotFound => {
            for suffix in [".lz4", ".gz", ".xz", ".zst", ".bz2"] {
                let path = lists.join(format!("{file}{suffix}"));
                if path.is_file() {
                    let out =
                        std::process::Command::new("/usr/lib/apt/apt-helper").arg("cat-file").arg(path).output()?;
                    if out.status.success() {
                        return String::from_utf8(out.stdout).map_err(io::Error::other);
                    }
                    return Err(io::Error::other(String::from_utf8_lossy(&out.stderr).into_owned()));
                }
            }
            Err(e)
        }
        result => result,
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn installer_uses_the_same_channel_addresses() {
        let installer = include_str!("../../../../install.sh");
        for (name, address) in [
            ("EARLY_REPO", RELEASES[0]),
            ("STABLE_REPO", RELEASES[1]),
            ("DEBIAN_EARLY_REPO", DEBIAN[0]),
            ("DEBIAN_STABLE_REPO", DEBIAN[1]),
        ] {
            assert_eq!(installer.lines().find_map(|line| line.strip_prefix(name)?.strip_prefix('=')), Some(address));
        }
    }

    #[test]
    fn source_families_and_own_sources() {
        let path = Path::new(APT_SOURCE);
        for pair in [RELEASES, DEBIAN] {
            for (from, to, current, requested) in [
                (pair[0], pair[1], Channel::Early, Channel::Stable),
                (pair[1], pair[0], Channel::Stable, Channel::Early),
            ] {
                let line = format!("  deb [signed-by=/etc/key.asc] {from}/ ./  # keep\r\n");
                let source = Source::read(path, false, |_| Ok(line.as_bytes().to_vec())).unwrap().unwrap();
                assert_eq!(source.channel, current);
                assert_eq!(source.replace(requested).unwrap().after, line.replace(from, to).into_bytes());
            }
        }
        for text in [
            "deb https://mirror.example/ ./\n".to_owned(),
            format!("# deb {} ./\n", RELEASES[0]),
            format!("deb {} ./\ndeb https://mirror.example/ ./\n", RELEASES[0]),
        ] {
            assert!(Source::read(path, false, |_| Ok(text.as_bytes().to_vec())).unwrap().is_none());
        }
    }
}
