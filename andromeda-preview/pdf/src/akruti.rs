//! Hindi in the Akruti fonts from before Unicode. Like the Nepali ones ([`crate::legacy`]) they draw Devanagari in the
//! places of Latin letters, so a file says "¤¸ÿˆÅ" or "yeQkeÀ" where the page shows "बैंक".
//!
//! Most of their letters are halves that a stem makes whole, and the same stem is the sign aa.

use crate::doc::Doc;
use crate::indic::{self, Syllable};
use crate::legacy;
use crate::letters::Letters;
use crate::object::Obj;
use std::collections::{HashMap, HashSet};
use std::sync::LazyLock;

const HALF: char = '\u{94d}';
const DOT: char = '\u{93c}';
const STEM: char = '\u{93e}';

/// Which places its letters have.
#[derive(Debug)]
pub struct Layout {
    names: Vec<&'static str>,
    draws: HashMap<u8, String>,
}

static LAYOUTS: LazyLock<Vec<Layout>> = LazyLock::new(|| {
    let mut out: Vec<Layout> = Vec::new();
    for line in include_str!("../data/akruti.txt").lines() {
        if let Some(names) = line.strip_prefix('=') {
            out.push(Layout { names: names.split_whitespace().collect(), draws: HashMap::new() });
        } else if let (Some((code, text)), Some(layout)) = (line.split_once(' '), out.last_mut())
            && let Ok(code) = u8::from_str_radix(code, 16)
        {
            layout.draws.insert(code, text.replace('R', "\u{e000}"));
        }
    }
    out
});

/// The place of a letter in Windows 1252, where the fonts have theirs.
fn place(c: char) -> Option<u8> {
    const HIGH: &str = "€\u{81}‚ƒ„…†‡ˆ‰Š‹Œ\u{8d}Ž\u{8f}\u{90}‘’“”•–—˜™š›œ\u{9d}žŸ";
    // Characters that stand for others in some files, by their looks.
    let c = match c {
        '•' => 'ˆ',
        '\u{2023}' => '‰',
        '\u{2024}' => 'Š',
        '\u{2025}' => '‹',
        '\u{3bc}' => 'µ',
        c => c,
    };
    HIGH.chars().position(|h| h == c).and_then(|at| u8::try_from(at + 0x80).ok()).or_else(|| u8::try_from(u32::from(c)).ok())
}

impl Layout {
    /// What a letter draws.
    pub(crate) fn draws(&self, c: char) -> Option<&str> {
        self.draws.get(&place(c)?).map(String::as_str)
    }

    /// The word that these letters draw.
    pub(crate) fn read(&self, letters: impl Iterator<Item = char>) -> Vec<Syllable> {
        // What is drawn, as a font of today would, and with which of the letters.
        let mut drawn: Vec<(String, Vec<usize>)> = Vec::new();
        // A dot that stands before its letter.
        let mut dot = None;
        for (i, c) in letters.enumerate() {
            let Some(text) = self.draws(c) else { continue };
            let mut rest = text;
            if let Some(after) = rest.strip_prefix(STEM) {
                // It makes the last letter whole, if that is a half.
                let last = drawn.iter_mut().rfind(|(t, _)| t.starts_with(letter));
                if let Some((half, with)) = last.filter(|(t, _)| t.ends_with(HALF)) {
                    half.pop();
                    with.push(i);
                } else {
                    drawn.push((STEM.to_string(), vec![i]));
                }
                rest = after;
            }
            match rest.chars().next() {
                None | Some('.') => {}
                Some(bow @ ('<' | '>')) => {
                    let sign = if bow == '<' { '\u{93f}' } else { '\u{940}' };
                    let text = format!("{sign}{}", &rest[1..]);
                    match drawn.last_mut().filter(|(t, _)| t.starts_with(STEM)) {
                        Some((stem, with)) => {
                            *stem = text;
                            with.push(i);
                        }
                        None => drawn.push((text, vec![i])),
                    }
                }
                Some('-') => {
                    if let Some((p, with)) = drawn.iter_mut().rfind(|(t, _)| t.starts_with(letter)) {
                        for (from, to) in [('प', 'फ'), ('व', 'क')] {
                            if let Some(after) = p.strip_prefix(from) {
                                *p = format!("{to}{after}");
                            }
                        }
                        p.push_str(&rest[1..]);
                        with.push(i);
                    }
                }
                Some(DOT) if !drawn.iter().rfind(|(t, _)| t.starts_with(letter)).is_some_and(|(t, _)| t.starts_with(dotted)) => dot = Some(i),
                Some(first) => {
                    let (mut text, mut with) = (rest.to_owned(), vec![i]);
                    if let Some(dot) = dot.take_if(|_| dotted(first)) {
                        text.insert(first.len_utf8(), DOT);
                        with.push(dot);
                    }
                    drawn.push((text, with));
                }
            }
        }
        let mut read = indic::read(drawn.iter().map(|(text, _)| text.as_str()));
        for syllable in &mut read {
            syllable.glyphs = syllable.glyphs.iter().flat_map(|g| drawn[*g].1.iter().copied()).collect();
            syllable.text = whole(&syllable.text);
        }
        read
    }
}

/// The letters that a dot makes others of.
fn dotted(c: char) -> bool {
    matches!(c, 'क' | 'ख' | 'ग' | 'ज' | 'ड' | 'ढ' | 'फ')
}

fn letter(c: char) -> bool {
    matches!(c, '\u{904}'..='\u{939}')
}

/// Letters and signs that are put together from others are one in Unicode.
fn whole(text: &str) -> String {
    const JOINED: [(&str, &str); 11] = [
        ("ाे", "ो"), ("ाै", "ौ"), ("ाॅ", "ॉ"), ("र्इ", "ई"), ("अा", "आ"), ("अो", "ओ"), ("अौ", "औ"), ("अॉ", "ऑ"), ("एे", "ऐ"), ("एॅ", "ऍ"),
        ("त्रृ", "ऋ"),
    ];
    JOINED.iter().fold(text.to_owned(), |t, (parts, one)| t.replace(parts, one))
}

/// Common words, by which the right layout shows.
const WORDS: &str = "के की का में है और से को पर बैंक ने यह कि एक तथा लिए हैं इस किया गया भारत वर्ष रिज़र्व भारतीय द्वारा या नहीं करने जाने था थी अन्य \
    सभी वित्तीय कार्य प्रबंध सरकार विकास संबंधी अनुसार";

/// The layout of a font, by its name, or by what it `says` in the file when its name was left out.
#[must_use]
pub fn layout(name: &str, says: &str) -> Option<&'static Layout> {
    static COMMON: LazyLock<HashSet<&str>> = LazyLock::new(|| WORDS.split_whitespace().collect());
    let name: String = name.rsplit('+').next().unwrap_or(name).split_whitespace().collect();
    if let Some(known) = LAYOUTS.iter().find(|l| l.names.iter().any(|n| name.starts_with(n))) {
        return Some(known);
    }
    LAYOUTS.iter().find(|layout| {
        let (mut words, mut common, mut different) = (0, 0, HashSet::new());
        for word in says.split_whitespace().take(4000) {
            words += 1;
            let read: String = layout.read(word.chars()).into_iter().map(|s| s.text).collect();
            if let Some(known) = COMMON.get(read.as_str()) {
                common += 1;
                different.insert(*known);
            }
        }
        different.len() >= 4 && common * 12 >= words
    })
}

/// The layout of each font of a page, for those that are for Hindi from before Unicode.
pub(crate) fn layouts(doc: &Doc, page: &Letters) -> Vec<Option<&'static Layout>> {
    // Some programs part one font over several of a name, and a word goes on from one to the next.
    let name = |font: &Obj| {
        let name = doc.resolve(font).dict()?.get("BaseFont")?.name().map(|n| String::from_utf8_lossy(n).into_owned())?;
        Some(name.rsplit('+').next().unwrap_or(&name).to_owned())
    };
    let names: Vec<String> = page.fonts.iter().map(|f| name(&f.resource).unwrap_or_default()).collect();
    let mut said: HashMap<&str, String> = HashMap::new();
    let mut all = String::new();
    legacy::spoken(page, |font, text| {
        said.entry(&names[font]).or_default().push_str(text);
        all.push_str(text);
    });
    let known: HashMap<&str, Option<&Layout>> = said
        .iter()
        .map(|(name, said)| {
            let by_words = || {
                let may_be = may_be(name, &said.chars().collect::<Vec<_>>());
                may_be.then(|| layout(name, &all).or_else(|| layout(name, &doc.said().all))).flatten()
            };
            (*name, layout(name, "").or_else(by_words))
        })
        .collect();
    names.iter().map(|n| known.get(n.as_str()).copied().flatten()).collect()
}

/// Whether text may be in one of these fonts, to look closer: in most of them every other letter has a stem of its own.
#[must_use]
pub fn may_be(name: &str, text: &[char]) -> bool {
    name.contains("Akruti") || text.iter().filter(|c| **c == '¸').count() * 12 > text.len()
}

#[cfg(test)]
mod tests {
    use super::*;

    fn read(name: &str, text: &str) -> String {
        let layout = layout(name, "").unwrap();
        text.split(' ').map(|w| layout.read(w.chars()).into_iter().map(|s| s.text).collect::<String>()).collect::<Vec<_>>().join(" ")
    }

    #[test]
    fn hindi_is_read_as_it_is_drawn() {
        assert_eq!(read("AkrutiOfficePriyaNormal", "¤¸ÿˆÅ ¨¸¸¢«¸ÄˆÅ ‚¸£ ‚¸ƒÄ œÏ¸½ûÅ¸ƒ¥¸ ˆ½Å ¬¸¿‰¡¸¸ ¢›¸©¸¸›¸"), "बैंक वार्षिक आर आई प्रोफाइल के संख्या निशान");
        assert_eq!(read("ABCDEF+AkrutiDevRahulBold", "Yeejleer³e efj]peJe& yeQkeÀ Heefj®eeueve nw Deewj cegPes efJeÊeer³e JeJeÌleJ³e"), "भारतीय रिज़र्व बैंक परिचालन है और मुझे वित्तीय वक्तव्य");
    }

    #[test]
    fn a_font_without_a_name_is_known_by_its_words() {
        let hindi = "¤¸ÿˆÅ ˆ½Å ¬¸½ Ÿ¸½¿ í¾ ‚¸¾£ ˆÅ¸";
        assert!(layout("MSTT31c489", hindi).is_some_and(|l| l.names[0] == "AkrutiOffice"));
        assert!(may_be("MSTT31c489", &hindi.chars().collect::<Vec<_>>()));
        for other in ["The bank keeps its report here and reads them well.", "Mes amis et ses belles pommes de terre", "g]kfn ;/sf/ sf] sfof{no"] {
            assert!(layout("Times", other).is_none() && !may_be("Times", &other.chars().collect::<Vec<_>>()));
        }
    }
}
