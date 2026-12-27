//! Which font a Word or Excel file names for one of a PDF: a file for others has to look right on computers that do not
//! have the fonts this one was made with.

use crate::encoding::{Face, Kind};
use crate::fonts::Font;
use crate::office::widths::{CALIBRI, CALIBRI_BOLD, CAMBRIA, CAMBRIA_BOLD};
use std::collections::HashMap;

/// Families that most computers have, or have another one with the same widths for. By their names in PDF files, small
/// and without spaces.
const COMMON: [(&str, &str); 68] = [
    ("arial", "Arial"),
    ("arialnarrow", "Arial Narrow"),
    ("arialblack", "Arial Black"),
    ("arialunicode", "Arial Unicode MS"),
    ("helvetica", "Arial"),
    ("helveticaneue", "Arial"),
    ("liberationsans", "Arial"),
    ("liberationsansnarrow", "Arial Narrow"),
    ("arimo", "Arial"),
    ("nimbussans", "Arial"),
    ("nimbussansl", "Arial"),
    ("texgyreheros", "Arial"),
    ("times", "Times New Roman"),
    ("timesnewroman", "Times New Roman"),
    ("liberationserif", "Times New Roman"),
    ("tinos", "Times New Roman"),
    ("nimbusroman", "Times New Roman"),
    ("nimbusromno9l", "Times New Roman"),
    ("texgyretermes", "Times New Roman"),
    ("courier", "Courier New"),
    ("couriernew", "Courier New"),
    ("liberationmono", "Courier New"),
    ("cousine", "Courier New"),
    ("nimbusmono", "Courier New"),
    ("nimbusmonl", "Courier New"),
    ("calibri", "Calibri"),
    ("calibrilight", "Calibri Light"),
    ("carlito", "Calibri"),
    ("cambria", "Cambria"),
    ("cambriamath", "Cambria Math"),
    ("caladea", "Cambria"),
    ("candara", "Candara"),
    ("consolas", "Consolas"),
    ("constantia", "Constantia"),
    ("corbel", "Corbel"),
    ("georgia", "Georgia"),
    ("gelasio", "Georgia"),
    ("verdana", "Verdana"),
    ("tahoma", "Tahoma"),
    ("trebuchetms", "Trebuchet MS"),
    ("trebuchet", "Trebuchet MS"),
    ("segoeui", "Segoe UI"),
    ("aptos", "Aptos"),
    ("garamond", "Garamond"),
    ("bookantiqua", "Book Antiqua"),
    ("palatinolinotype", "Palatino Linotype"),
    ("palatino", "Palatino Linotype"),
    ("centurygothic", "Century Gothic"),
    ("century", "Century"),
    ("centuryschoolbook", "Century Schoolbook"),
    ("newcenturyschlbk", "Century Schoolbook"),
    ("centuryschl", "Century Schoolbook"),
    ("c059", "Century Schoolbook"),
    ("p052", "Palatino Linotype"),
    ("urwpalladiol", "Palatino Linotype"),
    ("texgyrepagella", "Palatino Linotype"),
    ("bookman", "Bookman Old Style"),
    ("bookmanoldstyle", "Bookman Old Style"),
    ("avantgarde", "Century Gothic"),
    ("itcavantgardegothic", "Century Gothic"),
    ("gillsansmt", "Gill Sans MT"),
    ("rockwell", "Rockwell"),
    ("lucidasansunicode", "Lucida Sans Unicode"),
    ("lucidaconsole", "Lucida Console"),
    ("franklingothicmedium", "Franklin Gothic Medium"),
    ("comicsansms", "Comic Sans MS"),
    ("impact", "Impact"),
    ("franklingothicbook", "Franklin Gothic Book"),
];

/// Fonts for Nepali and Hindi, and the one that their Latin letters are like.
const NEPALI: [(&str, &str); 8] = [
    ("kokila", "Times New Roman"),
    ("aparajita", "Times New Roman"),
    ("sanskrit", "Times New Roman"),
    ("mangal", "Arial"),
    ("nirmala", "Arial"),
    ("utsaah", "Arial"),
    ("kalimati", "Arial"),
    ("lohitdevanagari", "Arial"),
];

/// How wide English text is in the families that stand in for others, in ems to a letter: name, kind, plain, bold.
const STAND_INS: [(&str, Kind, f64, f64); 6] = [
    ("Arial", Kind::Sans, 0.4501, 0.4849),
    ("Calibri", Kind::Sans, 0.4154, 0.4248),
    ("Arial Narrow", Kind::Sans, 0.3691, 0.3976),
    ("Times New Roman", Kind::Serif, 0.4087, 0.4341),
    ("Cambria", Kind::Serif, 0.4144, 0.4568),
    ("Courier New", Kind::Mono, 0.6001, 0.6001),
];

/// How often letters come in English text.
const OFTEN: [(char, f64); 27] = [
    (' ', 18.0), ('e', 12.7), ('t', 9.1), ('a', 8.2), ('o', 7.5), ('i', 7.0), ('n', 6.7), ('s', 6.3), ('h', 6.1), ('r', 6.0), ('d', 4.3),
    ('l', 4.0), ('u', 2.8), ('c', 2.8), ('m', 2.4), ('w', 2.4), ('f', 2.2), ('g', 2.0), ('y', 2.0), ('p', 1.9), ('b', 1.5), ('v', 1.0),
    ('k', 0.77), (',', 1.2), ('.', 1.2), ('0', 0.3), ('1', 0.3),
];

/// The font to name for one of the file.
#[derive(Clone, Debug, PartialEq)]
pub struct Named {
    pub family: String,
    /// It stands in for one that most computers do not have.
    pub other: bool,
    /// Its letters may be much smaller or larger than those of the font named for it at the same size.
    pub small: bool,
    bold: bool,
    italic: bool,
    /// The widths the file tells, where it is the same font.
    own: HashMap<char, f64>,
}

impl Named {
    /// How wide a letter is in the named font, in ems.
    #[must_use]
    pub fn width(&self, c: char) -> Option<f64> {
        let c = match c {
            '\u{2018}' | '\u{2019}' => '\'',
            '\u{a0}' => ' ',
            c => c,
        };
        if !self.other && let Some(w) = self.own.get(&c) {
            return Some(*w);
        }
        let table = match (self.family.as_str(), self.bold) {
            ("Calibri" | "Calibri Light", false) => &CALIBRI,
            ("Calibri", true) => &CALIBRI_BOLD,
            ("Cambria", false) => &CAMBRIA,
            ("Cambria", true) => &CAMBRIA_BOLD,
            ("Courier New", _) => return Some(0.6001),
            (name @ ("Arial" | "Arial Narrow" | "Times New Roman"), _) => {
                let family = if name == "Times New Roman" { "Times" } else { "Helvetica" };
                let w = Font::standard(&Face { family: family.into(), bold: self.bold, italic: self.italic, like: None }).width(c)?;
                return Some(if name == "Arial Narrow" { 0.82 * w } else { w });
            }
            _ => return None,
        };
        let at = u32::from(c).checked_sub(32)? as usize;
        table.get(at).map(|w| f64::from(*w) / 1000.0)
    }
}

/// How wide usual text is in a font of the file, by the letters it has: next to a standard font, whose width is known.
/// None when it has too few letters to tell.
fn wide(font: &Font) -> Option<f64> {
    let told = font.told();
    let serif = font.face.kind() == Kind::Serif;
    let usual = Font::standard(&Face { family: if serif { "Times" } else { "Helvetica" }.into(), ..font.face.clone() });
    let (mut own, mut other, mut seen) = (0.0, 0.0, 0.0);
    for (c, often) in OFTEN {
        if let (Some(a), Some(b)) = (told.get(&c).filter(|w| **w > 0.0), usual.width(c)) {
            own += a * often;
            other += b * often;
            seen += often;
        }
    }
    let base = match (serif, font.face.bold) {
        (true, false) => 0.4087,
        (true, true) => 0.4341,
        (false, false) => 0.4501,
        (false, true) => 0.4849,
    };
    (seen > 25.0).then(|| own / other * base)
}

/// A family's name without what differs from file to file.
fn plain(name: &str) -> String {
    name.chars().filter(char::is_ascii_alphanumeric).collect::<String>().to_lowercase()
}

#[must_use]
pub fn named(font: &Font) -> Named {
    let of = |family: &str, other: bool| Named { small: false, family: family.to_owned(), other, bold: font.face.bold, italic: font.face.italic, own: if other { HashMap::new() } else { font.told() } };
    let own = plain(&font.face.family);
    let own = own.strip_suffix("regular").unwrap_or(&own);
    if let Some((_, name)) = COMMON.iter().find(|(key, _)| *key == own) {
        return of(name, false);
    }
    if let Some((_, name)) = NEPALI.iter().find(|(key, _)| own.starts_with(key)) {
        return Named { small: true, ..of(name, true) };
    }
    let kind = font.face.kind();
    let wide = wide(font);
    let near = STAND_INS.iter().filter(|s| s.1 == kind).min_by(|a, b| {
        let off = |s: &(&str, Kind, f64, f64)| wide.map_or(0.0, |w| (if font.face.bold { s.3 } else { s.2 } - w).abs());
        off(a).total_cmp(&off(b))
    });
    of(near.map_or("Arial", |n| n.0), true)
}
