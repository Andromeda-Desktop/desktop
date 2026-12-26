//! What the bytes of a simple font mean and how wide they are.

use crate::doc::Doc;
use crate::object::{Dict, Obj};
use crate::tables::{
    HELVETICA, HELVETICA_BOLD, MAC, PDF_DOC, STANDARD, TIMES, TIMES_BOLD, TIMES_BOLD_ITALIC, TIMES_ITALIC, WIN,
};
use std::collections::HashMap;
use std::sync::OnceLock;

/// The character of a `PDFDocEncoding` byte.
#[must_use]
pub fn pdf_doc(b: u8) -> char {
    char::from_u32(u32::from(PDF_DOC[usize::from(b)])).unwrap_or('\u{fffd}')
}

/// The text a glyph's name stands for: the Adobe Glyph List, then "uniXXXX" and "uXXXXX".
#[must_use]
pub fn glyph_text(name: &str) -> Option<String> {
    static LIST: OnceLock<HashMap<&'static str, String>> = OnceLock::new();
    let list = LIST.get_or_init(|| {
        include_str!("../data/glyphs.txt")
            .lines()
            .filter_map(|line| {
                let mut words = line.split(' ');
                let name = words.next()?;
                Some((name, words.filter_map(|w| char::from_u32(u32::from_str_radix(w, 16).ok()?)).collect()))
            })
            .collect()
    });
    let stem = name.split('.').next().unwrap_or(name);
    if let Some(text) = list.get(name).or_else(|| list.get(stem)) {
        return Some(text.clone());
    }
    let code = |digits: &str| char::from_u32(u32::from_str_radix(digits, 16).ok()?).map(String::from);
    if let Some(digits) = stem.strip_prefix("uni").filter(|d| d.len() >= 4 && d.is_ascii()) {
        return code(&digits[..4]);
    }
    stem.strip_prefix('u').filter(|d| (4..=6).contains(&d.len())).and_then(code)
}

/// The style of a font as its name tells it.
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct Face {
    pub family: String,
    pub bold: bool,
    pub italic: bool,
}

/// A family of the standard 14 the font belongs to or looks like.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Kind {
    Sans,
    Serif,
    Mono,
}

impl Face {
    /// From a font's name in the file: "ABCDEF+Arial-BoldMT" is Arial, bold.
    #[must_use]
    pub fn from_name(name: &str) -> Self {
        let name = name.split_once('+').filter(|(tag, _)| tag.len() == 6).map_or(name, |(_, rest)| rest);
        let lower = name.to_lowercase();
        let has = |words: &[&str]| words.iter().any(|w| lower.contains(w));
        let family = name.split(['-', ',']).next().unwrap_or(name);
        let family = match family.trim_end_matches("MT").trim_end_matches("PS") {
            "" | "Helv" | "HeBo" => "Helvetica",
            "TiRo" | "TiBo" | "TiIt" | "TiBI" | "TimesNewRoman" => "Times",
            "Cour" | "CoBo" | "CourierNew" => "Courier",
            other => other,
        };
        Self {
            family: family.to_owned(),
            bold: has(&["bold", "black", "heavy", "hebo", "tibo", "tibi", "cobo"]),
            italic: has(&["italic", "oblique", "tiit", "tibi"]),
        }
    }

    #[must_use]
    pub fn kind(&self) -> Kind {
        let lower = self.family.to_lowercase();
        let has = |words: &[&str]| words.iter().any(|w| lower.contains(w));
        if has(&["courier", "mono", "consol", "typewriter"]) {
            Kind::Mono
        } else if has(&["times", "serif", "georgia", "garamond", "minion", "palatino", "cambria", "book", "roman"])
            && !lower.contains("sans")
        {
            Kind::Serif
        } else {
            Kind::Sans
        }
    }

    /// The standard font to write with, and its widths by WinAnsi byte; `None` for Courier's one width.
    #[must_use]
    pub fn standard(&self) -> (&'static str, Option<&'static [u16; 256]>) {
        match (self.kind(), self.bold, self.italic) {
            (Kind::Sans, false, false) => ("Helvetica", Some(&HELVETICA)),
            (Kind::Sans, false, true) => ("Helvetica-Oblique", Some(&HELVETICA)),
            (Kind::Sans, true, false) => ("Helvetica-Bold", Some(&HELVETICA_BOLD)),
            (Kind::Sans, true, true) => ("Helvetica-BoldOblique", Some(&HELVETICA_BOLD)),
            (Kind::Serif, false, false) => ("Times-Roman", Some(&TIMES)),
            (Kind::Serif, true, false) => ("Times-Bold", Some(&TIMES_BOLD)),
            (Kind::Serif, false, true) => ("Times-Italic", Some(&TIMES_ITALIC)),
            (Kind::Serif, true, true) => ("Times-BoldItalic", Some(&TIMES_BOLD_ITALIC)),
            (Kind::Mono, false, false) => ("Courier", None),
            (Kind::Mono, true, false) => ("Courier-Bold", None),
            (Kind::Mono, false, true) => ("Courier-Oblique", None),
            (Kind::Mono, true, true) => ("Courier-BoldOblique", None),
        }
    }

    /// The font dictionary of [`Self::standard`].
    #[must_use]
    pub fn standard_dict(&self) -> Dict {
        Dict::new().with("Type", "Font").with("Subtype", "Type1").with("BaseFont", self.standard().0).with("Encoding", "WinAnsiEncoding")
    }
}

/// A font that writes one byte for each letter.
#[derive(Clone, Debug)]
pub struct SimpleFont {
    pub face: Face,
    bytes: HashMap<char, u8>,
    widths: [f64; 256],
}

impl SimpleFont {
    #[must_use]
    pub fn standard(face: &Face) -> Self {
        let widths = face.standard().1.map_or([600.0; 256], |w| w.map(f64::from));
        Self { face: face.clone(), bytes: by_char(&WIN), widths }
    }

    /// Reads a font of the file; `None` when it is of another kind or may lack letters: a font inside the file often
    /// holds only the ones already in use.
    #[must_use]
    pub fn read(doc: &Doc, dict: &Dict) -> Option<Self> {
        let subtype = doc.at(dict, "Subtype");
        if !matches!(subtype.name(), Some(b"Type1" | b"TrueType")) {
            return None;
        }
        let name = doc.at(dict, "BaseFont").name().map(|n| String::from_utf8_lossy(n).into_owned()).unwrap_or_default();
        let descriptor = doc.dict_at(dict, "FontDescriptor");
        if ["FontFile", "FontFile2", "FontFile3"].iter().any(|k| descriptor.has(k)) && name.as_bytes().get(6) == Some(&b'+') {
            return None;
        }
        if ["ZapfDingbats", "Symbol"].iter().any(|s| name.contains(s)) {
            return None;
        }
        let face = Face::from_name(&name);
        let encoding = doc.at(dict, "Encoding");
        let base = encoding.dict().map_or_else(|| encoding.clone(), |d| doc.at(d, "BaseEncoding"));
        let table = match base.name() {
            Some(b"WinAnsiEncoding") => &WIN,
            Some(b"MacRomanEncoding") => &MAC,
            Some(b"PDFDocEncoding") => &PDF_DOC,
            _ if subtype.name() == Some(b"TrueType") => &WIN,
            _ => &STANDARD,
        };
        let mut chars: Vec<Option<char>> = table.iter().map(|&c| char::from_u32(u32::from(c)).filter(|c| *c != '\0')).collect();
        if let Some(d) = encoding.dict() {
            let mut at = 0;
            for item in doc.at(d, "Differences").array().unwrap_or_default() {
                match item {
                    Obj::Int(n) => at = usize::try_from(*n).unwrap_or(256),
                    Obj::Name(n) => {
                        if let Some(slot) = chars.get_mut(at) {
                            *slot = std::str::from_utf8(n).ok().and_then(glyph_text).and_then(|t| t.chars().next());
                        }
                        at += 1;
                    }
                    _ => {}
                }
            }
        }
        let mut bytes = HashMap::new();
        for (b, c) in chars.iter().enumerate().rev() {
            if let (Some(c), Ok(b)) = (c, u8::try_from(b)) {
                bytes.insert(*c, b);
            }
        }
        let given = doc.numbers_at(dict, "Widths");
        let mut widths = [0.0; 256];
        if given.is_empty() {
            let standard = Self::standard(&face);
            for (c, b) in &bytes {
                widths[usize::from(*b)] = standard.width(*c).unwrap_or(0.0) * 1000.0;
            }
        } else {
            let first = doc.at(dict, "FirstChar").int().and_then(|v| usize::try_from(v).ok()).unwrap_or(0);
            for (slot, w) in widths.iter_mut().skip(first).zip(given) {
                *slot = w;
            }
            // A letter without a width is one the font does not have.
            bytes.retain(|_, b| widths[usize::from(*b)] > 0.0);
        }
        Some(Self { face, bytes, widths })
    }

    /// The bytes that write `text`; `None` when a letter is missing.
    #[must_use]
    pub fn encode(&self, text: &str) -> Option<Vec<u8>> {
        text.chars().map(|c| self.byte(c)).collect()
    }

    fn byte(&self, c: char) -> Option<u8> {
        // Letters that print as another when a font has only that one.
        let plain = match c {
            '\u{a0}' | '\u{202f}' => ' ',
            '\u{ad}' | '\u{2010}' | '\u{2011}' => '-',
            other => other,
        };
        self.bytes.get(&c).or_else(|| self.bytes.get(&plain)).copied()
    }

    /// In ems.
    fn width(&self, c: char) -> Option<f64> {
        Some(self.widths[usize::from(self.byte(c)?)] / 1000.0)
    }

    /// The width of a line at 1 point.
    #[must_use]
    pub fn measure(&self, text: &str) -> f64 {
        text.chars().filter_map(|c| self.width(c)).sum()
    }
}

fn by_char(table: &[u16; 256]) -> HashMap<char, u8> {
    // The lowest byte wins, so a space is 0x20 and not 0xa0.
    (0..=255u8).rev().filter_map(|b| Some((char::from_u32(u32::from(table[usize::from(b)])).filter(|c| *c != '\0')?, b))).collect()
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn glyph_names() {
        assert_eq!(glyph_text("Aacute").as_deref(), Some("Á"));
        assert_eq!(glyph_text("a.sc").as_deref(), Some("a"));
        assert_eq!(glyph_text("uni0928").as_deref(), Some("न"));
        assert_eq!(glyph_text("nothing"), None);
    }

    #[test]
    fn faces() {
        let face = Face::from_name("ABCDEF+Arial-BoldMT");
        assert_eq!((face.family.as_str(), face.bold, face.standard().0), ("Arial", true, "Helvetica-Bold"));
        assert_eq!(Face::from_name("TimesNewRomanPS-ItalicMT").standard().0, "Times-Italic");
        assert_eq!(Face::from_name("CoBo").standard().0, "Courier-Bold");
    }

    #[test]
    fn standard_fonts_measure() {
        let font = SimpleFont::standard(&Face::from_name("Helv"));
        assert!((font.measure("AWi é") - 2.667).abs() < 0.001);
        assert_eq!(font.encode("é€"), Some(vec![0xe9, 0x80]));
        assert_eq!(font.encode("न"), None);
    }
}
