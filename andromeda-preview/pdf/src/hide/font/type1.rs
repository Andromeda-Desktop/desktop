//! `Type 1` fonts with some of their glyphs.

use crate::encoding::glyph_text;
use crate::fonts::standard;
use std::collections::{BTreeMap, BTreeSet};

fn unlock(data: &[u8], mut key: u16) -> Vec<u8> {
    data.iter()
        .map(|&c| {
            let p = c ^ key.to_be_bytes()[0];
            key = (u16::from(c).wrapping_add(key)).wrapping_mul(52845).wrapping_add(22719);
            p
        })
        .collect()
}

fn lock(data: &[u8], mut key: u16) -> Vec<u8> {
    data.iter()
        .map(|&p| {
            let c = p ^ key.to_be_bytes()[0];
            key = (u16::from(c).wrapping_add(key)).wrapping_mul(52845).wrapping_add(22719);
            c
        })
        .collect()
}

fn find(data: &[u8], what: &[u8]) -> Option<usize> {
    data.windows(what.len()).position(|w| w == what)
}

/// Without the marks between the parts that some files keep.
fn plain(data: &[u8]) -> Vec<u8> {
    let mut out = Vec::new();
    let mut at = 0;
    while let Some([0x80, kind @ (1 | 2), a, b, c, d]) = data.get(at..at + 6).and_then(|h| <[u8; 6]>::try_from(h).ok()) {
        let long = u32::from_le_bytes([a, b, c, d]) as usize;
        out.extend_from_slice(data.get(at + 6..at.saturating_add(6 + long)).unwrap_or_default());
        at = at.saturating_add(6 + long);
        _ = kind;
    }
    if at == 0 { data.to_vec() } else { out }
}

struct Font {
    clear: Vec<u8>,
    /// What is locked, opened, without its first four bytes.
    own: Vec<u8>,
    glyphs: BTreeMap<String, std::ops::Range<usize>>,
    /// The part with the glyphs, from the first to behind the last.
    all: std::ops::Range<usize>,
}

fn open(data: &[u8]) -> Option<Font> {
    let data = plain(data);
    let mut at = find(&data, b"eexec")? + 5;
    while data.get(at).is_some_and(u8::is_ascii_whitespace) {
        at += 1;
    }
    let locked = &data[at..];
    let hex = locked.get(..8)?.iter().all(|b| b.is_ascii_hexdigit() || b.is_ascii_whitespace());
    let own = if hex {
        let digits: Vec<u8> = locked.iter().filter_map(|b| char::from(*b).to_digit(16)).filter_map(|d| u8::try_from(d).ok()).collect();
        unlock(&digits.as_chunks::<2>().0.iter().map(|p| p[0] << 4 | p[1]).collect::<Vec<_>>(), 55665)
    } else {
        unlock(locked, 55665)
    };
    let own = own.get(4..)?.to_vec();
    let mut at = find(&own, b"/CharStrings")? + 12;
    let mut glyphs = BTreeMap::new();
    let mut all: Option<std::ops::Range<usize>> = None;
    // Each is: /name length RD bytes ND
    while let Some(slash) = own[at..].iter().position(|b| *b == b'/' || own_end(*b)).map(|p| at + p) {
        if own[slash] != b'/' {
            if own.get(slash..slash + 3) == Some(b"end") {
                break;
            }
            at = slash + 1;
            continue;
        }
        let mut words = own[slash + 1..].splitn(4, |b| b.is_ascii_whitespace());
        let (name, long, mark) = (words.next()?, words.next()?, words.next()?);
        let long: usize = std::str::from_utf8(long).ok()?.parse().ok()?;
        let from = slash + 1 + name.len() + 1 + long.to_string().len() + 1 + mark.len() + 1;
        let mut end = from.checked_add(long)?;
        end += own.get(end..)?.iter().position(|b| *b == b'\n' || *b == b'\r' || *b == b'/').unwrap_or(0);
        while own.get(end).is_some_and(|b| *b == b'\n' || *b == b'\r') {
            end += 1;
        }
        glyphs.insert(String::from_utf8_lossy(name).into_owned(), slash..end);
        all = Some(all.map_or(slash, |a| a.start)..end);
        at = end;
    }
    let clear = data[..find(&data, b"eexec")? + 5].to_vec();
    Some(Font { clear, own, glyphs, all: all? })
}

const fn own_end(b: u8) -> bool {
    b == b'e'
}

pub(super) fn count(data: &[u8]) -> Option<usize> {
    open(data).map(|f| f.glyphs.len())
}

/// The usual codes of the letter and the accent a glyph is made of: `asb adx ady bchar achar seac`.
fn joined(font: &Font, name: &str, skip: usize) -> Option<[u32; 2]> {
    let own = &font.own[font.glyphs.get(name)?.clone()];
    let mut at = 0;
    for _ in 0..3 {
        at += own[at..].iter().position(u8::is_ascii_whitespace)? + 1;
    }
    let shape = unlock(&own[at..], 4330);
    let mut at = skip;
    let mut values: Vec<u32> = Vec::new();
    while let Some(&b) = shape.get(at) {
        let next = |n: usize| shape.get(at + n).copied().unwrap_or(0);
        at += match b {
            12 if next(1) == 6 => return if let [.., a, b] = values.as_slice() { Some([*a, *b]) } else { None },
            14 => return None,
            0..=31 => {
                values.clear();
                if b == 12 { 2 } else { 1 }
            }
            32..=246 => {
                values.push(u32::from(b).saturating_sub(139));
                1
            }
            247..=250 => {
                values.push((u32::from(b) - 247) * 256 + u32::from(next(1)) + 108);
                2
            }
            251..=254 => {
                values.push(0);
                2
            }
            255 => {
                values.push(u32::from_be_bytes([next(1), next(2), next(3), next(4)]));
                5
            }
        };
    }
    None
}

/// The font with the glyphs of these codes, each told by its name or by what it says: the file, the sizes of its parts,
/// and the name of each code.
#[allow(clippy::type_complexity)]
pub(super) fn again(data: &[u8], codes: &[(u32, Option<String>, Option<String>)]) -> Option<(Vec<u8>, [usize; 3], BTreeMap<u32, String>)> {
    let font = open(data)?;
    let mut names: BTreeMap<u32, String> = BTreeMap::new();
    let listed = listed(&font.clear);
    let by_letter = |says: Option<&str>| {
        let same = font.glyphs.keys().filter(|n| says.is_some() && glyph_text(n).as_deref() == says);
        same.min_by_key(|n| n.len()).cloned()
    };
    for (code, name, says) in codes {
        let known = |n: &String| font.glyphs.contains_key(n);
        let name = name.clone().filter(known).or_else(|| listed.get(code).cloned().filter(known)).or_else(|| by_letter(says.as_deref()));
        names.insert(*code, name.unwrap_or_else(|| ".notdef".to_owned()));
    }
    let skip = find(&font.own, b"/lenIV").and_then(|at| std::str::from_utf8(font.own.get(at + 6..at + 9)?).ok()?.trim().parse().ok()).unwrap_or(4);
    let kept: BTreeSet<&str> = names.values().map(String::as_str).chain([".notdef"]).collect();
    let mut kept: BTreeSet<String> = kept.into_iter().map(str::to_owned).collect();
    for code in kept.iter().filter_map(|n| joined(&font, n, skip)).flatten().collect::<Vec<_>>() {
        kept.insert(standard(code).iter().find_map(|t| by_letter(Some(t)))?);
    }
    let mut own = b"\0\0\0\0".to_vec();
    own.extend_from_slice(&font.own[..font.all.start]);
    for range in kept.iter().filter_map(|n| font.glyphs.get(n)) {
        own.extend_from_slice(&font.own[range.clone()]);
        if !own.ends_with(b"\n") {
            own.push(b'\n');
        }
    }
    // What follows the glyphs, up to the row of zeros that ends most files.
    let rest = &font.own[font.all.end..];
    own.extend_from_slice(&rest[..find(rest, b"closefile").map_or(rest.len(), |e| e + 9)]);
    own.push(b'\n');
    // Its own list of codes says which glyphs it had.
    let clear = unlisted(&font.clear);
    let own = lock(&own, 55665);
    let end = [vec![b'0'; 512], b"\ncleartomark\n".to_vec()].concat();
    let mut out = clear;
    out.push(b'\n');
    let parts = [out.len(), own.len(), end.len()];
    out.extend(own);
    out.extend(end);
    Some((out, parts, names))
}

/// `dup 65 /A put`: the font's own codes.
fn listed(clear: &[u8]) -> BTreeMap<u32, String> {
    let text = String::from_utf8_lossy(clear);
    let words: Vec<&str> = text.split_ascii_whitespace().collect();
    let one = |w: &[&str]| (w[0] == "dup" && w[3] == "put").then(|| Some((w[1].parse().ok()?, w[2].strip_prefix('/')?.to_owned()))).flatten();
    words.windows(4).filter_map(one).collect()
}

/// The clear part with the usual codes in place of the font's own.
fn unlisted(clear: &[u8]) -> Vec<u8> {
    let Some(from) = find(clear, b"/Encoding") else { return clear.to_vec() };
    let rest = &clear[from..];
    if rest[9..].trim_ascii_start().starts_with(b"StandardEncoding") {
        return clear.to_vec();
    }
    // It ends with "readonly def", or "def" when nothing is written into it.
    let last = rest.windows(4).take(20_000).rposition(|w| w == b" put").map_or(9, |i| i + 4);
    let Some(end) = find(&rest[last..], b"def").map(|e| last + e + 3) else { return clear.to_vec() };
    [&clear[..from], b"/Encoding StandardEncoding def", &clear[from + end..]].concat()
}
