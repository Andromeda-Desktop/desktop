//! What a downloaded app file is, told from what is in it and never by running it: a Debian package, an `AppImage` or an
//! Android app. `andromeda-app-file` does the reading in a sandbox; the app store starts it with the file as stdin.

pub mod apk;
pub mod appimage;
pub mod deb;
pub mod desktop;
pub mod unpack;

use std::io::{Read, Seek, SeekFrom};

use anyhow::Result;
use serde::{Deserialize, Serialize};

/// Icons and desktop files are small; anything beyond these is no icon.
pub const MAX_ICON: u64 = 4 * 1024 * 1024;
pub const MAX_TEXT: u64 = 1024 * 1024;

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "kebab-case")]
pub enum Kind {
    Deb,
    AppImage,
    /// An Android app, whole or in parts.
    Apk,
    /// A web page that was saved in place of the file.
    Page,
    Empty,
    #[default]
    Other,
}

/// Everything here was written by whoever made the file, so it is a claim and not a fact.
#[allow(clippy::struct_excessive_bools)]
#[derive(Clone, Debug, Default, PartialEq, Eq, Serialize, Deserialize)]
#[serde(default)]
pub struct Look {
    pub kind: Kind,
    /// Bytes of the file, and how many it should have; 0 when the file does not tell.
    pub size: u64,
    pub whole: u64,
    /// The file ends before what it says it holds.
    pub cut: bool,
    /// As the distributions write it: amd64, arm64, i386, armhf, all; empty when unknown.
    pub architecture: String,
    /// Only a Debian package has one.
    pub package: String,
    pub name: String,
    pub summary: String,
    pub version: String,
    pub maker: String,
    pub homepage: String,
    /// Bytes on disk once it is installed; 0 when unknown.
    pub installed: u64,
    /// The desktop file that starts it, without ".desktop".
    pub launch: String,
    /// The window class it names, and its `AppStream` id.
    pub window: String,
    pub component: String,
    /// The desktop file itself, of an `AppImage`.
    pub desktop: String,
    /// "png" or "svg"; empty without one.
    pub icon: String,
    /// It brings no app for the launcher: a library, a driver, a command.
    pub no_app: bool,
    /// Its scripts add a source of the maker's own, so updates of the system bring its next version.
    pub updates: bool,
    /// An `AppImage` that starts only where the old FUSE 2 library is installed.
    pub old_runtime: bool,
    /// An `AppImage` whose contents only its own program can read.
    pub closed: bool,
    /// An Android app that came in parts, packed into one file.
    pub bundle: bool,
}

/// What the first bytes say, whatever the file is called. An Android app starts like any ZIP file: `look` tells it apart.
pub fn kind_of(head: &[u8]) -> Kind {
    if head.is_empty() {
        return Kind::Empty;
    }
    if head.starts_with(b"!<arch>\ndebian-binary") {
        return Kind::Deb;
    }
    if head.starts_with(b"\x7fELF") && head.len() > 11 && head[8..10] == *b"AI" && matches!(head[10], 1 | 2) {
        return Kind::AppImage;
    }
    let text = String::from_utf8_lossy(&head[..head.len().min(1024)]).to_lowercase();
    let text = text.trim_start_matches(['\u{feff}', ' ', '\t', '\r', '\n']);
    if text.starts_with("<!doctype html") || text.starts_with("<html") {
        return Kind::Page;
    }
    Kind::Other
}

/// Looks at `file` in two steps: `first` gets what the start of the file tells, at once; the answer has the rest, with the
/// icon's bytes. A package of 150 MB takes some seconds to go through.
pub fn look<F: Read + Seek + Send>(
    file: &mut F,
    languages: &[String],
    first: &mut dyn FnMut(&Look),
) -> Result<(Look, Vec<u8>)> {
    // Not metadata(): the sandbox has no stat.
    let size = file.seek(SeekFrom::End(0))?;
    file.rewind()?;
    let mut head = Vec::new();
    file.take(4096).read_to_end(&mut head)?;
    file.rewind()?;
    let mut look = Look { kind: kind_of(&head), size, ..Look::default() };
    let icon = match look.kind {
        Kind::Deb => deb::look(file, languages, &mut look, first)?,
        Kind::AppImage => appimage::look(file, languages, &mut look, first)?,
        Kind::Other if head.starts_with(apk::START) => {
            apk::look(file, &mut look, first)?;
            Vec::new()
        }
        Kind::Apk | Kind::Page | Kind::Empty | Kind::Other => {
            first(&look);
            Vec::new()
        }
    };
    Ok((look, icon))
}

/// The best of the icons an app brings: one of 256 to 512 pixels, else a drawing, else the largest. `sizes`: (pixels, 0
/// for a drawing).
pub(crate) fn best_icon(sizes: &[u32]) -> Option<usize> {
    let rank = |pixels: u32| match pixels {
        256..=512 => (3, 512 - pixels),
        0 => (2, 0),
        513.. => (1, u32::MAX - pixels),
        _ => (0, pixels),
    };
    sizes.iter().enumerate().max_by_key(|(_, pixels)| rank(**pixels)).map(|(at, _)| at)
}

/// The pixels of ".../hicolor/256x256/apps/x.png"; 0 for a drawing.
pub(crate) fn icon_pixels(path: &str) -> u32 {
    if path.to_lowercase().ends_with(".svg") {
        return 0;
    }
    let size = |part: &str| part.split_once('x').and_then(|(wide, _)| wide.parse().ok());
    path.split('/').find_map(size).unwrap_or(48)
}

/// "png" or "svg" from the bytes, not from the name.
pub(crate) fn picture_kind(bytes: &[u8]) -> &'static str {
    if bytes.starts_with(b"\x89PNG\r\n\x1a\n") {
        return "png";
    }
    let head = String::from_utf8_lossy(&bytes[..bytes.len().min(4096)]).into_owned();
    if head.contains("<svg") || (head.contains("<?xml") && head.contains("svg")) { "svg" } else { "" }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn the_content_counts_and_not_the_name() {
        assert_eq!(kind_of(b""), Kind::Empty);
        assert_eq!(kind_of(b"!<arch>\ndebian-binary   1342943816  0"), Kind::Deb);
        assert_eq!(kind_of(b"!<arch>\nlibx.o/         "), Kind::Other, "a static library is an archive too");
        assert_eq!(kind_of(b"\x7fELF\x02\x01\x01\x00AI\x02\x00"), Kind::AppImage);
        assert_eq!(kind_of(b"\x7fELF\x02\x01\x01\x00\x00\x00\x00\x00"), Kind::Other, "a plain program");
        assert_eq!(kind_of(b"\n  <!DOCTYPE HTML><title>404</title>"), Kind::Page);
        assert_eq!(kind_of(b"MZ\x90\x00"), Kind::Other);
    }

    #[test]
    fn an_icon_that_is_sharp_in_the_window_comes_first() {
        assert_eq!(best_icon(&[48, 512, 256, 1024, 0]), Some(2));
        assert_eq!(best_icon(&[48, 1024, 0]), Some(2));
        assert_eq!(best_icon(&[48, 1024, 2048]), Some(1));
        assert_eq!(best_icon(&[16, 48, 22]), Some(1));
        assert_eq!(best_icon(&[]), None);
        assert_eq!(icon_pixels("./usr/share/icons/hicolor/256x256/apps/a.png"), 256);
        assert_eq!(icon_pixels("usr/share/icons/hicolor/scalable/apps/a.svg"), 0);
    }
}
