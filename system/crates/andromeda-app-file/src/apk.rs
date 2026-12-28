//! Android apps: an APK, or a bundle of one that came in parts (`.apks`, `.apkm`, `.xapk`). Both are ZIP files, and the
//! names in them tell which. Name, version and icon stand in Android's own binary formats: the runner of Android apps
//! reads those (andromeda-store's android.rs).

use std::io::{Read, Seek, SeekFrom};

use anyhow::{Context, Result, ensure};

use crate::{Kind, Look};

/// Where a ZIP file begins.
pub const START: &[u8] = b"PK\x03\x04";
const ENTRY: &[u8] = b"PK\x01\x02";
const END: &[u8] = b"PK\x05\x06";
const END_64: &[u8] = b"PK\x06\x06";
const LOCATOR_64: &[u8] = b"PK\x06\x07";
/// The end record is 22 bytes and may have a remark of up to 64 KB behind it.
const MAX_TAIL: u64 = 22 + 65_535;
/// A list of names larger than this is no app's.
const MAX_LIST: u64 = 64 * 1024 * 1024;

fn number(bytes: &[u8], at: usize, length: usize) -> u64 {
    bytes[at..at + length].iter().rev().fold(0, |sum, byte| sum << 8 | u64::from(*byte))
}

pub fn look<F: Read + Seek>(file: &mut F, look: &mut Look, first: &mut dyn FnMut(&Look)) -> Result<()> {
    let from = look.size.saturating_sub(MAX_TAIL);
    file.seek(SeekFrom::Start(from))?;
    let mut tail = Vec::new();
    file.take(MAX_TAIL).read_to_end(&mut tail)?;
    let Some((start, length)) = list(file, &tail, from)? else {
        // The list of what is in it comes last, so a download that stopped has none.
        let mut head = Vec::new();
        file.rewind()?;
        file.take(4096).read_to_end(&mut head)?;
        if starts_like_an_app(&head) {
            (look.kind, look.cut) = (Kind::Apk, true);
        }
        first(look);
        return Ok(());
    };
    ensure!(length <= MAX_LIST && start.saturating_add(length) <= look.size, "the list points outside of the file");
    file.seek(SeekFrom::Start(start))?;
    let mut names = vec![0; usize::try_from(length)?];
    file.read_exact(&mut names).context("the list of files")?;
    if let Some(bundle) = app_in(&names) {
        (look.kind, look.bundle) = (Kind::Apk, bundle);
    }
    first(look);
    Ok(())
}

/// Where the list of files lies: (start, bytes); `None` when the file has no end record.
fn list<F: Read + Seek>(file: &mut F, tail: &[u8], from: u64) -> Result<Option<(u64, u64)>> {
    let Some(at) = tail.windows(4).rposition(|part| part == END).filter(|at| at + 22 <= tail.len()) else {
        return Ok(None);
    };
    let (length, start) = (number(tail, at + 12, 4), number(tail, at + 16, 4));
    // More than 4 GB: a second record in front of this one has the real numbers.
    if start == u64::from(u32::MAX)
        && let Some(locator) = at.checked_sub(20).filter(|l| tail[*l..].starts_with(LOCATOR_64))
    {
        let record = number(tail, locator + 8, 8);
        ensure!(record < from + locator as u64, "the end record points outside of the file");
        let mut large = [0; 56];
        file.seek(SeekFrom::Start(record))?;
        file.read_exact(&mut large).context("the end record")?;
        ensure!(large.starts_with(END_64), "no end record where it should be");
        return Ok(Some((number(&large, 48, 8), number(&large, 40, 8))));
    }
    Ok(Some((start, length)))
}

/// Whether the names are those of an Android app: `Some(true)` for a bundle, `Some(false)` for a single APK.
fn app_in(mut list: &[u8]) -> Option<bool> {
    let mut bundle = false;
    while list.len() >= 46 && list.starts_with(ENTRY) {
        let (name, extra, remark) = (number(list, 28, 2), number(list, 30, 2), number(list, 32, 2));
        let end = 46 + usize::try_from(name).ok()?;
        let name = list.get(46..end)?;
        if name == b"AndroidManifest.xml" {
            return Some(false);
        }
        bundle |= is_part(name);
        list = list.get(end + usize::try_from(extra + remark).ok()?..)?;
    }
    bundle.then_some(true)
}

/// An APK at the top, or where Google's bundletool puts them. One deeper inside is something an archive just holds.
fn is_part(name: &[u8]) -> bool {
    let inner = name.strip_prefix(b"splits/").unwrap_or(name);
    inner.ends_with(b".apk") && !inner.contains(&b'/')
}

/// What a half download still shows: the first of its files.
fn starts_like_an_app(head: &[u8]) -> bool {
    let mut left = head;
    while let Some(at) = left.windows(4).position(|part| part == START) {
        left = &left[at..];
        if left.len() < 30 {
            return false;
        }
        let end = 30 + usize::try_from(number(left, 26, 2)).unwrap_or(usize::MAX);
        let Some(name) = left.get(30..end) else { return false };
        let known = [&b"AndroidManifest.xml"[..], b"classes.dex", b"resources.arsc"].contains(&name);
        if known || name.starts_with(b"META-INF/com/android/") || name.starts_with(b"assets/dexopt/") || is_part(name) {
            return true;
        }
        left = &left[4..];
    }
    false
}

#[cfg(test)]
mod tests {
    use std::io::Cursor;

    use super::*;

    /// A ZIP file with empty files of these names.
    fn zip(names: &[&str], large: bool) -> Vec<u8> {
        let (mut out, mut list) = (Vec::new(), Vec::<u8>::new());
        for name in names {
            let length = u16::try_from(name.len()).unwrap().to_le_bytes();
            out.extend(START.iter().chain(&[0; 22]).chain(&length).chain(&[0; 2]).chain(name.as_bytes()));
            list.extend(ENTRY.iter().chain(&[0; 24]).chain(&length).chain(&[0; 16]).chain(name.as_bytes()));
        }
        let (start, length) = (out.len() as u64, list.len() as u64);
        out.extend(list);
        if large {
            let record = out.len() as u64;
            out.extend(END_64.iter().chain(&[0; 36]).chain(&length.to_le_bytes()).chain(&start.to_le_bytes()));
            out.extend(LOCATOR_64.iter().chain(&[0; 4]).chain(&record.to_le_bytes()).chain(&[0; 4]));
        }
        let word = |number: u64| if large { u32::MAX } else { u32::try_from(number).unwrap() }.to_le_bytes();
        out.extend(END.iter().chain(&[0; 8]).chain(&word(length)).chain(&word(start)).chain(&[0; 2]));
        out
    }

    fn told(bytes: &[u8]) -> Result<(Kind, bool, bool)> {
        let mut found = Look { size: bytes.len() as u64, kind: Kind::Other, ..Look::default() };
        let mut asked = 0;
        look(&mut Cursor::new(bytes), &mut found, &mut |_| asked += 1)?;
        assert_eq!(asked, 1, "the window waits for the first answer");
        Ok((found.kind, found.bundle, found.cut))
    }

    #[test]
    fn an_app_is_told_from_other_archives() -> Result<()> {
        assert_eq!(told(&zip(&["classes.dex", "AndroidManifest.xml"], false))?, (Kind::Apk, false, false));
        assert_eq!(told(&zip(&["icon.png", "base.apk", "split_config.en.apk"], false))?, (Kind::Apk, true, false));
        assert_eq!(told(&zip(&["toc.pb", "splits/base-master.apk"], false))?, (Kind::Apk, true, false));
        assert_eq!(told(&zip(&["icon.png", "org.a.b.apk"], true))?, (Kind::Apk, true, false));
        assert_eq!(told(&zip(&["photos/a.jpg", "backup/old.apk"], false))?, (Kind::Other, false, false));
        assert_eq!(told(&zip(&["docs/AndroidManifest.xml"], false))?, (Kind::Other, false, false));
        assert_eq!(told(&zip(&[], false))?, (Kind::Other, false, false));
        Ok(())
    }

    #[test]
    fn a_download_that_stopped_is_told_by_its_first_files() -> Result<()> {
        let app =
            zip(&["META-INF/com/android/build/gradle/app-metadata.properties", "classes.dex", "res/a.xml"], false);
        assert_eq!(told(&app[..app.len() / 2])?, (Kind::Apk, false, true));
        let other = zip(&["photos/a.jpg", "photos/b.jpg", "photos/c.jpg"], false);
        assert_eq!(told(&other[..other.len() / 2])?, (Kind::Other, false, false));
        Ok(())
    }

    #[test]
    fn numbers_that_lead_outside_are_errors() {
        let mut bytes = zip(&["AndroidManifest.xml"], false);
        let at = bytes.len() - 6;
        bytes[at..at + 4].copy_from_slice(&0xffff_0000_u32.to_le_bytes());
        assert!(told(&bytes).is_err());
        let mut large = zip(&["AndroidManifest.xml"], true);
        let at = large.len() - 22 - 12;
        large[at..at + 8].copy_from_slice(&u64::MAX.to_le_bytes());
        assert!(told(&large).is_err());
        let mut names = zip(&["AndroidManifest.xml"], false);
        let entry = names.windows(4).position(|part| part == ENTRY).unwrap();
        names[entry + 28..entry + 30].copy_from_slice(&u16::MAX.to_le_bytes());
        assert_eq!(told(&names).unwrap(), (Kind::Other, false, false));
    }
}
