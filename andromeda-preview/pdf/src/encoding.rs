//! What the bytes of a simple font mean and how wide they are.

use crate::doc::Doc;
use crate::object::Dict;
use crate::tables::{HELVETICA, HELVETICA_BOLD, PDF_DOC, TIMES, TIMES_BOLD, TIMES_BOLD_ITALIC, TIMES_ITALIC};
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
            .filter(|line| !line.starts_with('#'))
            .filter_map(|line| {
                let mut words = line.split(' ');
                let name = words.next()?;
                Some((name, words.filter_map(|w| char::from_u32(u32::from_str_radix(w, 16).ok()?)).collect()))
            })
            .chain(TEX.split_whitespace().collect::<Vec<_>>().as_chunks::<2>().0.iter().filter_map(|[name, code]| Some((*name, char::from_u32(u32::from_str_radix(code, 16).ok()?)?.to_string()))))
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
    if let Some(letter) = stem.strip_prefix('u').filter(|d| (4..=6).contains(&d.len())).and_then(code) {
        return Some(letter);
    }
    // Letters drawn as one: "T_h".
    if stem.contains('_') { stem.split('_').map(|part| if part.is_empty() { None } else { glyph_text(part) }).collect() } else { None }
}

/// Names of the signs in the fonts of TeX that the list does not have.
const TEX: &str = "circlecopyrt 25EF owner 220B negationslash 0338 mapsto 21A6 latticetop 22A4 floorleft 230A floorright 230B \
    ceilingleft 2308 ceilingright 2309 angbracketleft 27E8 angbracketright 27E9 wreathproduct 2240 coproduct 2210 unionsq 2294 \
    intersectionsq 2293 subsetsqequal 2291 supersetsqequal 2292 equivasymptotic 224D greatermuch 226B lessmuch 226A \
    precedesequal 2AAF followsequal 2AB0 follows 227B precedes 227A similarequal 2243 reflexsubset 2286 reflexsuperset 2287 \
    arrowlefttophalf 21BC arrowleftbothalf 21BD arrowrighttophalf 21C0 arrowrightbothalf 21C1 arrownortheast 2197 \
    arrowsoutheast 2198 arrownorthwest 2196 arrowsouthwest 2199 triangle 25B3 triangleinv 25BD triangleright 25B7 \
    triangleleft 25C1 lscript 2113 dotlessj 0237 vector 20D7 tie 2040 star 22C6 slurbelow 2323 slurabove 2322 flat 266D \
    natural 266E sharp 266F multicloseleft 22C9 multicloseright 22CA turnstileleft 22A2 turnstileright 22A3 emptyset 2205 \
    logicaland 2227 logicalor 2228 unionmulti 228E circledivide 2298 diamondmath 22C4 openbullet 2218 asteriskmath 2217 \
    square 25A1 squaresolid 25A0 check 2713 maltesecross 2720 circleR 00AE backprime 2035 lozengesolid 29EB \
    lessorequalslant 2A7D greaterorequalslant 2A7E lessorsimilar 2272 greaterorsimilar 2273 epsilon1 03B5 pi1 03D6 rho1 03F1 \
    sigma1 03C2 theta1 03D1 phi1 03D5 ff FB00 ffi FB03 ffl FB04 compwordmark 200C perthousandzero 0030";

/// The style of a font as its name tells it.
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct Face {
    pub family: String,
    pub bold: bool,
    pub italic: bool,
    /// What the file says it looks like, for a name that does not tell.
    pub like: Option<Kind>,
}

/// A family of the standard 14 the font belongs to or looks like.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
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
        // "Book-Antiqua" is one name; what follows a dash is most often a style.
        let whole = name.split(',').next().unwrap_or(name);
        let styled = ["bold", "ital", "obli", "reg", "rom", "medi", "light", "black", "heavy", "thin", "book", "cond", "semi", "demi", "extra", "ultra", "narrow", "normal", "sc", "caps"];
        let family = match whole.split_once('-') {
            Some((_, rest)) if rest.len() > 4 && rest.chars().all(|c| c.is_ascii_alphabetic()) && !styled.iter().any(|w| rest.to_lowercase().contains(w)) => whole,
            _ => name.split(['-', ',']).next().unwrap_or(name),
        };
        let family = match family.trim_end_matches("MT").trim_end_matches("PS") {
            "" | "Helv" | "HeBo" => "Helvetica",
            "TiRo" | "TiBo" | "TiIt" | "TiBI" | "TimesNewRoman" => "Times",
            "Cour" | "CoBo" | "CourierNew" => "Courier",
            other => other,
        };
        Self {
            family: family.to_owned(),
            bold: has(&["bold", "black", "heavy", "cmbx", "sfbx", "hebo", "tibo", "tibi", "cobo"]) || (lower.contains("-medi") && !lower.contains("medium")),
            italic: has(&["italic", "oblique", "tiit", "tibi", "slanted", "cmti", "cmbxti", "sfti", "sfbi", "sfsl", "cmsl", "-mediital", "-reguital"]),
            like: None,
        }
    }

    /// With what a font's description in the file adds to its name.
    #[must_use]
    pub fn told(mut self, doc: &Doc, descriptor: &Dict) -> Self {
        let flags = doc.at(descriptor, "Flags").int().unwrap_or(0);
        self.bold |= flags & 1 << 18 != 0 || doc.at(descriptor, "FontWeight").number().is_some_and(|w| w >= 600.0);
        self.italic |= flags & 1 << 6 != 0 || doc.at(descriptor, "ItalicAngle").number().is_some_and(|a| a.abs() > 1.0);
        self.like = if flags & 1 != 0 {
            Some(Kind::Mono)
        } else if flags & 1 << 1 != 0 {
            Some(Kind::Serif)
        } else {
            None
        };
        self
    }

    #[must_use]
    pub fn kind(&self) -> Kind {
        self.known().or(self.like).unwrap_or(Kind::Sans)
    }

    /// The kind, when the name tells it.
    #[must_use]
    pub fn known(&self) -> Option<Kind> {
        let lower = self.family.to_lowercase();
        let has = |words: &[&str]| words.iter().any(|w| lower.contains(w));
        if has(&["courier", "mono", "consol", "typewriter", "cmtt", "nimbusmon", "menlo", "ocra", "ocrb"]) {
            Some(Kind::Mono)
        } else if lower.contains("sans") || has(&["gothic", "helvetica", "arial", "verdana", "tahoma", "calibri", "segoe", "roboto"]) {
            Some(Kind::Sans)
        } else if has(&[
            "times", "serif", "georgia", "garamond", "minion", "palatino", "pagella", "palladio", "cambria", "caladea", "bookman",
            "roman", "termes", "nimbusrom", "p052", "c059", "bookman", "lucidabright", "utopia", "warnock", "libertin", "stix", "bodoni", "baskerville", "caslon", "century", "charter", "didot", "antiqua", "cmr", "cmbx", "cmmi", "cmti", "cmsy", "cmcsc", "sfrm", "sfbx", "sfti", "slab", "mincho", "constantia", "latinmodernroman", "latinmodernmath", "lmmath", "lmroman", "merriweather", "playfair", "crimson",
            "ming", "song", "kozmin", "batang", "simsun", "kaiti", "lisu",
        ]) {
            Some(Kind::Serif)
        } else {
            None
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
}
