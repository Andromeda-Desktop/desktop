//! Andromeda's own: how wide the letters of Office's fonts are and how tall their lines, so a document keeps its lines
//! and pages on a computer without those fonts. The numbers are in office_fonts.txt, made by
//! andromeda-office/tools/office_fonts.py mostly out of BetterOffice's tables (Apache-2.0), and in word_fonts.txt, made by
//! fonts_in_pdfs.py out of PDFs that Word wrote: the fonts of Nepali, Hindi and Arabic, and others that those lack.

use std::collections::{HashMap, HashSet};
use std::sync::{Mutex, OnceLock, PoisonError};

/// What is known of a font that isn't here. Everything is in ems.
#[derive(Debug)]
pub struct Office {
    /// The line: how far above the baseline, the gap included, and how far below.
    pub line: Option<(f64, f64)>,
    /// How much of it is the gap above the letters, and whether it is an East Asian font's.
    pub gap: f64,
    pub asian: bool,
    widths: Option<&'static Widths>,
    /// How much wider than what stands in for it.
    wider: f32,
    /// How wide ARABIC is in it, in ems: Arabic letters change with their neighbours, so they are held together.
    arabic: f32,
}

/// How wide ARABIC is in Arial, and in its bold.
const ARIAL: (f32, f32) = (12.15, 12.75);

/// Words that hold the common letters in all their forms.
const ARABIC: &str = "\u{627}\u{644}\u{639}\u{631}\u{628}\u{64a}\u{629} \u{648}\u{627}\u{644}\u{645}\u{62f}\u{64a}\u{646}\u{629} \u{641}\u{64a} \u{643}\u{62a}\u{627}\u{628} \u{645}\u{646} \u{627}\u{644}\u{633}\u{644}\u{627}\u{645} \u{62d}\u{642} \u{647}\u{630}\u{627}";

/// How much wider than its own the Arabic letters of `face` are drawn to be as wide as `wanted` says.
fn arabic(face: &crate::FontFace, wanted: f32) -> f32 {
    let own: f32 = ARABIC.split(' ').flat_map(|w| crate::shape(face, w, &[], |c| c)).map(|g| g.x_advance as f32).sum();
    let own = own / face.upem.max(1.0) as f32;
    if own > 0.0 { (wanted / own).clamp(0.6, 1.6) } else { 1.0 }
}

/// The same for a font nobody here has, or that has no Arabic letters: Word takes those of Arial.
pub fn arabic_like_arial(family: &str, bold: bool, face: &crate::FontFace) -> f32 {
    static KNOWN: OnceLock<Mutex<HashMap<(u32, bool), f32>>> = OnceLock::new();
    if !face.family.contains("Arabic") || family.eq_ignore_ascii_case(&face.family) {
        return 1.0;
    }
    let mut known = KNOWN.get_or_init(Mutex::default).lock().unwrap_or_else(PoisonError::into_inner);
    *known.entry((face.id(), bold)).or_insert_with(|| arabic(face, if bold { ARIAL.1 } else { ARIAL.0 }))
}

#[derive(Debug)]
struct Widths {
    /// Whether enough letters are known to set text by them; else they only say how wide the font is.
    full: bool,
    ascii: [u16; 95],
    others: Vec<(u32, u16)>,
}

impl Widths {
    fn of(&self, c: char) -> Option<f32> {
        let code = u32::from(c);
        let width = match code.checked_sub(0x20).and_then(|i| self.ascii.get(i as usize)) {
            Some(w) => *w,
            None => match self.others.binary_search_by_key(&code, |o| o.0).ok().and_then(|i| self.others.get(i)) {
                Some(w) => w.1,
                None => return self.of(like(c)?),
            },
        };
        (width > 0).then(|| f32::from(width) / 1000.0)
    }
}

/// Letters as wide as another: with a mark above or below it, or drawn like it in Cyrillic or Greek.
#[rustfmt::skip]
const LIKE: &[(char, &str)] = &[
    ('A', "ÀÁÂÃÄÅĀĂĄǍȀȂȦΑАḀẠẢẤẦẨẪẬẮẰẲẴẶ"),
    ('B', "ΒВḂḄḆ"),
    ('C', "ÇĆĈĊČСḈ"),
    ('D', "ĎĐḊḌḎḐḒ"),
    ('E', "ÈÉÊËĒĔĖĘĚȄȆȨΕЀЁЕḔḖḘḚḜẸẺẼẾỀỂỄỆ"),
    ('F', "Ḟ"),
    ('G', "ĜĞĠĢǦḠ"),
    ('H', "ĤĦȞΗНḢḤḦḨḪ"),
    ('I', "ÌÍÎÏĨĪĬĮİǏȈȊΙІЇḬḮỈỊ"),
    ('J', "ĴЈ"),
    ('K', "ĶǨΚḰḲḴ"),
    ('L', "ĹĻŁḶḸḺḼ"),
    ('M', "ΜМḾṀṂ"),
    ('N', "ÑŃŅŇΝṄṆṈṊ"),
    ('O', "ÒÓÔÕÖŌŎŐǑǪǬȌȎȪȬȮȰΟОṌṎṐṒỌỎỐỒỔỖỘ"),
    ('P', "ΡРṔṖ"),
    ('R', "ŔŖŘȐȒṘṚṜṞ"),
    ('S', "ŚŜŞŠȘЅṠṢṤṦṨ"),
    ('T', "ŢŤȚΤТṪṬṮṰ"),
    ('U', "ÙÚÛÜŨŪŬŮŰŲǓǕǗǙǛȔȖṲṴṶṸṺỤỦ"),
    ('V', "ṼṾ"),
    ('W', "ŴẀẂẄẆẈ"),
    ('X', "ΧХẊẌ"),
    ('Y', "ÝŶŸȲΥẎỲỴỶỸ"),
    ('Z', "ŹŻŽΖẐẒẔ"),
    ('a', "àáâãäåāăąǎȁȃȧаḁạảấầẩẫậắằẳẵặ"),
    ('b', "ḃḅḇ"),
    ('c', "çćĉċčсḉ"),
    ('d', "đḋḍḏḑḓ"),
    ('e', "èéêëēĕėęěȅȇȩеѐёḕḗḙḛḝẹẻẽếềểễệ"),
    ('f', "ḟ"),
    ('g', "ĝğġģǧḡ"),
    ('h', "ĥħȟḣḥḧḩḫẖ"),
    ('i', "ìíîïĩīĭįıǐȉȋіїḭḯỉị"),
    ('j', "ĵј"),
    ('k', "ķǩḱḳḵ"),
    ('l', "ĺļłḷḹḻḽ"),
    ('m', "ḿṁṃ"),
    ('n', "ñńņňṅṇṉṋ"),
    ('o', "òóôõöōŏőǒǫǭȍȏȫȭȯȱοоṍṏṑṓọỏốồổỗộ"),
    ('p', "рṕṗ"),
    ('r', "ŕŗřȑȓṙṛṝṟ"),
    ('s', "śŝşšșѕṡṣṥṧṩ"),
    ('t', "ţțṫṭṯṱẗ"),
    ('u', "ùúûüũūŭůűųǔǖǘǚǜȕȗṳṵṷṹṻụủ"),
    ('v', "ṽṿ"),
    ('w', "ŵẁẃẅẇẉẘ"),
    ('x', "хẋẍ"),
    ('y', "ýÿŷȳуẏẙỳỵỷỹ"),
    ('z', "źżžẑẓẕ"),
];

fn like(c: char) -> Option<char> {
    static LETTERS: OnceLock<HashMap<char, char>> = OnceLock::new();
    LETTERS.get_or_init(|| LIKE.iter().flat_map(|(base, same)| same.chars().map(|c| (c, *base))).collect()).get(&c).copied()
}

impl Office {
    /// How wide `text`, the letters drawn as one, is; nothing where one of them isn't known.
    pub fn width(&self, text: &str) -> Option<f32> {
        let widths = self.widths.filter(|w| w.full || matches!(text, " " | "\u{a0}"))?;
        let mut all = None;
        for c in text.chars() {
            if matches!(c, '\u{300}'..='\u{36f}' | '\u{200b}'..='\u{200f}' | '\u{fe00}'..='\u{fe0f}') {
                continue;
            }
            // Joined letters are not as wide as each alone.
            if matches!(c, '\u{600}'..='\u{dff}') {
                return None;
            }
            all = Some(all.unwrap_or(0.0) + widths.of(c)?);
        }
        all
    }

    pub fn has(&self, c: char) -> bool {
        self.widths.is_some_and(|w| w.full && w.of(c).is_some())
    }

    /// How much wider or narrower than its own the letters of `face` are best drawn to stand in for this font.
    pub fn stretch(&'static self, face: &crate::FontFace) -> f32 {
        static KNOWN: OnceLock<Mutex<HashMap<(usize, u32), f32>>> = OnceLock::new();
        let key = (std::ptr::from_ref(self) as usize, face.id());
        let known = KNOWN.get_or_init(Mutex::default);
        if let Some(v) = known.lock().unwrap_or_else(PoisonError::into_inner).get(&key) {
            return *v;
        }
        let v = self.stretched(face);
        known.lock().unwrap_or_else(PoisonError::into_inner).insert(key, v);
        v
    }

    fn stretched(&self, face: &crate::FontFace) -> f32 {
        let Some(widths) = self.widths else { return self.wider };
        let (mut named, mut own) = (0.0, 0.0);
        let family = &face.family;
        // What stands in for a font is another face for each script: each is held against letters of its own.
        let letters = if family.contains("Devanagari") || matches!(family.as_str(), "Mukta" | "Kalimati") {
            "कककगचजटडतततथदनननपपबभमममयययरररररलववसससहा\u{93e}\u{93e}\u{93e}\u{93e}\u{940}\u{940}\u{93f}"
        } else if family.contains("Arabic") {
            return arabic(face, self.arabic);
        } else if family.contains("CJK") {
            // Every ideograph is as wide as the em, here as there.
            return 1.0;
        } else {
            "aabcdeeefghiijklmnnooprrssttuvwxyzAEST"
        };
        for c in letters.chars() {
            let Some(w) = widths.of(c) else { continue };
            let Some(g) = crate::shape(face, c.encode_utf8(&mut [0; 4]), &[], |c| c).first().map(|g| g.x_advance as f32) else { continue };
            named += w;
            own += g / face.upem.max(1.0) as f32;
        }
        let ratio = if own > 0.0 { named / own } else { 1.0 };
        // A letter drawn a little narrow or wide looks worse than one a hair off its place.
        if (0.97..=1.03).contains(&ratio) { 1.0 } else { ratio.clamp(0.6, 1.6) }
    }
}

struct Tables {
    lines: HashMap<&'static str, ((f64, f64), f32)>,
    gaps: HashMap<&'static str, f64>,
    bold_lines: HashMap<&'static str, (f64, f64)>,
    /// By name and by bold + 2 * italic.
    widths: HashMap<&'static str, [Option<(&'static Widths, (f64, f64))>; 4]>,
    arabic: HashMap<&'static str, (f32, f32)>,
    asian: HashSet<&'static str>,
}

fn tables() -> &'static Tables {
    static TABLES: OnceLock<Tables> = OnceLock::new();
    TABLES.get_or_init(|| {
        let mut t = Tables { lines: HashMap::new(), gaps: HashMap::new(), bold_lines: HashMap::new(), widths: HashMap::new(), arabic: HashMap::new(), asian: HashSet::new() };
        for line in include_str!("office_fonts.txt").lines().chain(include_str!("word_fonts.txt").lines()) {
            let part: Vec<&'static str> = line.split('|').collect();
            let number = |i: usize| part.get(i).and_then(|v| v.parse::<f64>().ok()).unwrap_or(0.0);
            match part.first() {
                Some(&kind @ ("T" | "B")) => {
                    let upem = number(2).max(1.0);
                    let (ascent, descent, gap) = (number(3) / upem, -number(4) / upem, number(5) / upem);
                    // Word gives a line in an East Asian font 1.3 times the font's own height, half of the rest on each
                    // side; any other font's gap goes above.
                    let held = if number(6) > 0.0 { ((ascent + descent) * 0.15, (ascent + descent) * 0.15) } else { (gap, 0.0) };
                    let m = (ascent + held.0, descent + held.1);
                    for name in part.get(1).into_iter().flat_map(|n| n.split(',')) {
                        if number(6) > 0.0 {
                            t.asian.insert(name);
                        }
                        t.gaps.insert(name, held.0);
                        if kind == "T" {
                            t.lines.insert(name, (m, number(7) as f32));
                        } else {
                            t.bold_lines.insert(name, m);
                        }
                    }
                }
                Some(&"W") => {
                    let style = part.get(2).copied().unwrap_or_default();
                    let style = usize::from(style.contains('b')) + 2 * usize::from(style.contains('i'));
                    let mut ascii = [0; 95];
                    for (to, w) in ascii.iter_mut().zip(part.get(6).copied().unwrap_or_default().split(' ')) {
                        *to = w.parse().unwrap_or(0);
                    }
                    let mut others: Vec<(u32, u16)> = part
                        .get(7)
                        .copied()
                        .unwrap_or_default()
                        .split(' ')
                        .filter_map(|o| o.split_once(':').and_then(|(c, w)| Some((c.parse().ok()?, w.parse().ok()?))))
                        .collect();
                    others.sort_unstable();
                    let widths: &'static Widths = Box::leak(Box::new(Widths { full: ascii.iter().filter(|w| **w > 0).count() >= 45, ascii, others }));
                    let m = ((number(3) + number(5)) / 1000.0, -number(4) / 1000.0);
                    if let Some(name) = part.get(1) {
                        t.gaps.entry(name).or_insert(number(5) / 1000.0);
                    }
                    if let Some(slot) = part.get(1).and_then(|n| t.widths.entry(n).or_default().get_mut(style)) {
                        *slot = Some((widths, m));
                    }
                }
                Some(&"A") => {
                    t.arabic.insert(part.get(1).copied().unwrap_or_default(), (number(2) as f32, number(3) as f32));
                }
                _ => {}
            }
        }
        t
    })
}

/// By how much Word makes the letters of a run `percent` wide (`w:w`) wider in `family`: by the
/// font's average width (`OS/2.xAvgCharWidth`) at that percentage, rounded down to whole font
/// units. And the units of its em, which each letter's width is rounded to. Measured in Word.
pub fn letter_scale(family: &str, face: &crate::FontFace, bold: bool, percent: f32) -> (f32, f32) {
    let family = family.trim().to_lowercase();
    // The fonts that stand in for these have the same letters, but another average.
    let (average, upem) = match (family.as_str(), bold) {
        ("arial", false) => (904.0, 2048.0),
        ("arial", true) => (980.0, 2048.0),
        ("times new roman", false) => (821.0, 2048.0),
        ("calibri", _) => (1037.0, 2048.0),
        ("ms mincho" | "ｍｓ 明朝" | "ms gothic" | "ｍｓ ゴシック", _) => (128.0, 256.0),
        _ => (face.avg_char_width as f32, face.upem as f32),
    };
    let plain = (percent / 100.0, upem.max(1.0));
    if !percent.is_finite() || !average.is_finite() || average < 1.0 || (percent - 100.0).abs() < 0.01 {
        return plain;
    }
    let scaled = (percent.round() * average / 100.0 + 1e-3).floor();
    if scaled < 1.0 { plain } else { (scaled / average, upem.max(1.0)) }
}

/// Whether `family` is by its name a font for Chinese, Japanese or Korean text.
pub fn is_east_asian(family: &str) -> bool {
    let name = family.trim().to_lowercase();
    name == "arial unicode ms"
        || name.chars().any(|c| matches!(c as u32, 0x1100..=0x11FF | 0x2E80..=0xD7FF | 0xF900..=0xFAFF | 0xFF01..=0xFFEF))
        || tables().asian.contains(name.as_str())
        || ["noto sans cjk", "noto serif cjk", "source han", "hiragino", "stsong", "stkaiti", "stheiti", "stfangsong", "stzhongsong"]
            .iter()
            .any(|k| name.starts_with(k))
}

/// Whether `family` is a font that comes with Word or Windows, or that Word has from its maker.
pub fn is_words(family: &str) -> bool {
    let name = family.trim().to_lowercase();
    let t = tables();
    // The ones with stand-ins of their very widths need no table.
    if ["arial", "times new roman", "courier new", "calibri", "cambria"].contains(&name.as_str()) {
        return true;
    }
    !name.is_empty() && name.len() <= 128 && (t.lines.contains_key(name.as_str()) || t.widths.contains_key(name.as_str()) || t.arabic.contains_key(name.as_str()))
}

/// What is known of `family`, for text drawn in a face of `drawn`; nothing when that is the font itself.
pub fn office(family: &str, drawn: &str, bold: bool, italic: bool) -> Option<&'static Office> {
    type Known = HashMap<(String, bool, bool), Option<&'static Office>>;
    static KNOWN: OnceLock<Mutex<Known>> = OnceLock::new();
    let family = family.trim();
    if family.is_empty() || family.len() > 128 || family.eq_ignore_ascii_case(drawn) {
        return None;
    }
    // LibreOffice gives a font with the ones to try after it.
    let mut name = family.split(';').next().unwrap_or(family).trim().to_lowercase();
    match name.as_str() {
        "ｍｓ 明朝" => name = "ms mincho".into(),
        "ｍｓ ｐ明朝" => name = "ms pmincho".into(),
        "ｍｓ ゴシック" => name = "ms gothic".into(),
        "ｍｓ ｐゴシック" => name = "ms pgothic".into(),
        _ => {}
    }
    let t = tables();
    if !t.lines.contains_key(name.as_str()) && !t.widths.contains_key(name.as_str()) && !t.arabic.contains_key(name.as_str()) {
        return None;
    }
    let mut known = KNOWN.get_or_init(Mutex::default).lock().unwrap_or_else(PoisonError::into_inner);
    *known.entry((name, bold, italic)).or_insert_with_key(|(name, ..)| {
        let of = t.widths.get(name.as_str());
        let style = usize::from(bold) + 2 * usize::from(italic);
        // A font without a bold or a slanted face of its own is thickened or slanted, and keeps its widths.
        let widths = of.and_then(|w| [style, style & 2, style & 1, 0].into_iter().find_map(|i| w.get(i).copied().flatten()));
        let line = t.lines.get(name.as_str());
        let bold_line = t.bold_lines.get(name.as_str()).filter(|_| bold);
        let m = bold_line.copied().or(line.map(|l| l.0)).or(widths.map(|w| w.1));
        let arabic = t.arabic.get(name.as_str()).copied().unwrap_or(ARIAL);
        let arabic = if bold { arabic.1 } else { arabic.0 };
        Some(Box::leak(Box::new(Office { line: m, gap: t.gaps.get(name.as_str()).copied().unwrap_or(0.0), asian: t.asian.contains(name.as_str()), widths: widths.map(|w| w.0), wider: line.map_or(1.0, |l| l.1), arabic })))
    })
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_font_that_is_not_here_keeps_its_widths_and_lines() {
        let verdana = office("Verdana", "DejaVu Sans", false, false).expect("known");
        assert_eq!(verdana.width("a"), Some(0.601));
        assert_eq!(verdana.width("e\u{301}"), verdana.width("e"));
        assert_eq!(verdana.width("\u{4e00}"), None);
        let (up, down) = verdana.line.expect("a line");
        assert!((up + down - 2489.0 / 2048.0).abs() < 1e-6);
        // The font itself, and one that nothing is known of.
        assert!(office("Verdana", "verdana", false, false).is_none());
        assert!(office("No Such Font", "DejaVu Sans", false, false).is_none());
    }

    #[test]
    fn a_japanese_font_has_the_taller_line_of_word() {
        for name in ["MS Mincho", "ＭＳ 明朝"] {
            let (up, down) = office(name, "Noto Serif CJK JP", false, false).and_then(|o| o.line).expect("a line");
            assert!((up + down - 1.3).abs() < 1e-3, "{name}");
        }
    }
}
