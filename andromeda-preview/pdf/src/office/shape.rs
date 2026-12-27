//! How wide words are whose letters join, set in the font that the file will name for them, and that font itself: it goes
//! into the file, so that Nepali and Hindi look the same on a computer that has other fonts.

use std::cell::RefCell;
use std::collections::HashMap;
use std::path::{Path, PathBuf};

pub const SANS: &str = "Noto Sans Devanagari";
pub const SERIF: &str = "Noto Serif Devanagari";

/// Large, so that widths are not rounded to a pixel.
const SIZE: i32 = 200;

/// The width of a word in ems.
#[must_use]
pub fn wide(word: &str, family: &str, bold: bool) -> f64 {
    type Known = HashMap<(String, String, bool), f64>;
    thread_local!(static KNOWN: RefCell<(Option<pango::Layout>, Known)> = RefCell::default());
    KNOWN.with_borrow_mut(|(layout, known)| {
        let key = (word.to_owned(), family.to_owned(), bold);
        if let Some(w) = known.get(&key) {
            return *w;
        }
        let layout = layout.get_or_insert_with(|| pango::Layout::new(&crate::faces::unfitted()));
        let mut font = pango::FontDescription::new();
        font.set_family(family);
        font.set_weight(if bold { pango::Weight::Bold } else { pango::Weight::Normal });
        font.set_absolute_size(f64::from(SIZE * pango::SCALE));
        layout.set_font_description(Some(&font));
        layout.set_text(word);
        let w = f64::from(layout.size().0) / f64::from(pango::SCALE) / f64::from(SIZE);
        if known.len() > 50_000 {
            known.clear();
        }
        known.insert(key, w);
        w
    })
}

/// The file of a font of this computer, plain or bold.
#[must_use]
pub fn file(family: &str, bold: bool) -> Option<Vec<u8>> {
    fn find(dir: &Path, name: &str, depth: usize) -> Option<PathBuf> {
        let mut inner = Vec::new();
        for entry in std::fs::read_dir(dir).ok()?.flatten() {
            // Asked of the folder, not of the file: the sandbox answers nothing else.
            if entry.file_type().is_ok_and(|t| t.is_dir()) {
                inner.push(entry.path());
            } else if entry.file_name() == name {
                return Some(entry.path());
            }
        }
        inner.sort();
        inner.into_iter().filter(|_| depth > 0).find_map(|d| find(&d, name, depth - 1))
    }
    let name = format!("{}-{}.ttf", family.replace(' ', ""), if bold { "Bold" } else { "Regular" });
    let path = ["/usr/share/fonts", "/usr/local/share/fonts"].iter().find_map(|d| find(Path::new(d), &name, 4))?;
    let data = std::fs::read(path).ok()?;
    // What says that it must not be put into files stays out.
    let restricted = face_rights(&data).is_none_or(|r| r & 0x000f == 2 || r & 0x0200 != 0);
    (!restricted && data.len() < 2_000_000).then_some(data)
}

/// What a font's maker allows, from its OS/2 table.
fn face_rights(data: &[u8]) -> Option<u16> {
    let two = |at: usize| Some(u16::from_be_bytes(data.get(at..at + 2)?.try_into().ok()?));
    let count = usize::from(two(4)?);
    let table = (0..count).map(|i| 12 + 16 * i).find(|&at| data.get(at..at + 4) == Some(b"OS/2"))?;
    let at = usize::try_from(u32::from_be_bytes(data.get(table + 8..table + 12)?.try_into().ok()?)).ok()?;
    two(at + 8)
}

/// The font as Office files hold it: its first 32 bytes mixed with a key, and the key.
#[must_use]
pub fn mixed(mut data: Vec<u8>, number: u8) -> (Vec<u8>, String) {
    // Any key does; it only has to stand in the list of fonts too.
    let mut key = *b"Andromeda-Viewer";
    key[15] = number;
    for (i, b) in data.iter_mut().take(32).enumerate() {
        *b ^= key[15 - i % 16];
    }
    let hex: String = key.iter().map(|b| format!("{b:02X}")).collect();
    (data, format!("{{{}-{}-{}-{}-{}}}", &hex[..8], &hex[8..12], &hex[12..16], &hex[16..20], &hex[20..]))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_font_is_mixed_with_its_key_from_the_end() {
        let (data, key) = mixed(vec![0; 40], 1);
        assert_eq!(key.len(), 38);
        let hex: String = key.chars().filter(char::is_ascii_hexdigit).collect();
        let back: Vec<u8> = (0..16).map(|i| u8::from_str_radix(&hex[2 * i..2 * i + 2], 16).unwrap()).rev().collect();
        assert_eq!(&data[..16], &back[..]);
        assert_eq!(&data[16..32], &back[..]);
        assert_eq!(data[32], 0);
    }
}
