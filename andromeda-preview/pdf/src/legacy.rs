//! Text of the Nepali fonts from before Unicode. Preeti, Kantipur, Himali and their kin draw Devanagari in the places
//! of Latin letters, so a file says "g]kfn" where the page shows "नेपाल". Here it is turned into what the page shows.
//!
//! They share the letters of the Nepali typewriter and differ in the number row and in a few signs. The vowel sign i
//! stands before its letter, the r over a letter after it, and a letter with no stem of its own is a half one with the
//! sign aa: so a syllable is gathered piece by piece and written in Unicode's order.

use crate::cut::Shapes;
use crate::doc::Doc;
use crate::fonts::{Font, shapes};
use crate::letters::{Letters, letters};
use crate::object::{Id, Obj};
use std::collections::{HashMap, HashSet};
use std::ops::Range;

/// How the fonts differ.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct Keys {
    /// The plain number row holds the digits and the shifted one letters, as in Himali and PCS Nepali. In Preeti,
    /// Kantipur and Sagarmatha it is the other way round.
    pub plain_digits: bool,
    /// The apostrophe holds the long u and the quote the short one, as in some fonts with plain digits.
    pub long_u_first: bool,
}

pub const PREETI: Keys = Keys { plain_digits: false, long_u_first: false };
pub const HIMALI: Keys = Keys { plain_digits: true, long_u_first: false };

const HALANT: char = '्';

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum Piece {
    /// A letter, whole or half (ending in a halant), or a joined group of them.
    Letter(&'static str),
    /// A vowel sign or a sign above or behind.
    Sign(char),
    /// The sign i, which stands before its letter.
    Before,
    /// The stroke that ends a half letter, or the sign aa.
    Stem,
    /// The r over the syllable it is written after.
    Reph,
    /// What is joined under or behind the letter before it.
    Joined(&'static str),
    /// The arm that makes another letter of the one before it.
    Arm,
    /// What stands by itself.
    Alone(&'static str),
}

/// The number row's letters, from 1 to 0, and its digits.
const ROW: [&str; 10] = ["ज्ञ", "द्द", "घ", "द्ध", "छ", "ट", "ठ", "ड", "ढ", "ण्"];
const DIGITS: [&str; 10] = ["१", "२", "३", "४", "५", "६", "७", "८", "९", "०"];

fn row(code: char) -> Option<(usize, bool)> {
    "1234567890".find(code).map(|at| (at, false)).or_else(|| "!@#$%^&*()".find(code).map(|at| (at, true)))
}

#[allow(clippy::too_many_lines)] // one table
fn piece(code: char, keys: Keys) -> Option<Piece> {
    use Piece::{Alone, Arm, Before, Joined, Letter, Reph, Sign, Stem};
    if let Some((at, shifted)) = row(code) {
        return Some(if shifted != keys.plain_digits { Alone(DIGITS[at]) } else { Letter(ROW[at]) });
    }
    if keys.long_u_first && matches!(code, '\'' | '"') {
        return Some(Sign(if code == '\'' { 'ू' } else { 'ु' }));
    }
    if keys.plain_digits {
        match code {
            'F' => return Some(Stem),
            '~' | '`' => return Some(Letter("ञ्")),
            '¤' => return Some(Sign('ँ')),
            '°' => return Some(Letter("ङ्क")),
            'é' => return Some(Letter("ङ्ग")),
            'ñ' | 'Ñ' => return Some(Letter("ङ")),
            'í' => return Some(Letter("ष")),
            '®' => return Some(Sign('ं')),
            _ => {}
        }
    }
    Some(match code {
        'q' => Letter("त्र"), 'w' => Letter("ध"), 'e' => Letter("भ"), 'r' => Letter("च"), 't' => Letter("त"),
        'y' => Letter("थ"), 'u' => Letter("ग"), 'i' => Letter("ष्"), 'o' => Letter("य"), 'p' => Letter("उ"),
        'a' => Letter("ब"), 's' => Letter("क"), 'd' => Letter("म"), 'g' => Letter("न"), 'h' => Letter("ज"),
        'j' => Letter("व"), 'k' => Letter("प"), ';' => Letter("स"), 'z' => Letter("श"), 'x' => Letter("ह"),
        'c' => Letter("अ"), 'v' => Letter("ख"), 'b' => Letter("द"), 'n' => Letter("ल"), '/' => Letter("र"),
        'Q' => Letter("त्त"), 'W' => Letter("ध्"), 'E' => Letter("भ्"), 'R' => Letter("च्"), 'T' => Letter("त्"),
        'Y' => Letter("थ्"), 'U' => Letter("ग्"), 'I' => Letter("क्ष्"), 'O' => Letter("इ"), 'P' => Letter("ए"),
        'A' => Letter("ब्"), 'S' => Letter("क्"), 'D' => Letter("म्"), 'G' => Letter("न्"), 'H' => Letter("ज्"),
        'J' => Letter("व्"), 'K' => Letter("प्"), ':' => Letter("स्"), 'Z' => Letter("श्"), 'X' => Letter("ह्"),
        'C' => Letter("ऋ"), 'V' => Letter("ख्"), 'B' => Letter("द्य"), 'N' => Letter("ल्"), '>' => Letter("श्र"),
        '?' => Letter("रु"), '~' => Letter("ञ्"), '`' => Letter("ञ"),
        'f' => Stem, 'l' => Before, '{' => Reph, 'm' => Arm,
        ']' => Sign('े'), '}' => Sign('ै'), '[' => Sign('ृ'), '\'' => Sign('ु'), '"' => Sign('ू'), 'L' => Sign('ी'),
        '+' => Sign('ं'), 'F' | '“' => Sign('ँ'), 'M' => Sign('ः'),
        '|' | '«' => Joined("्र"), 'Ø' => Joined("्य"), '\\' => Joined("्"), '¥' => Letter("र्\u{200d}"),
        '.' => Alone("।"), ',' => Alone(","), '-' => Alone("("), '_' => Alone(")"), '=' => Alone("."),
        '<' => Alone("?"), '÷' => Alone("/"), 'æ' => Alone("“"), 'Æ' => Alone("”"), '±' => Alone("+"),
        'Ö' => Alone("="), '×' => Alone("×"), 'Û' => Alone("!"), 'Ü' => Alone("%"), 'Ù' => Alone(";"),
        '…' => Alone("‘"), 'Ú' => Alone("’"), 'ç' => Alone("ॐ"), '˜' => Sign('ऽ'), '\u{ad}' => Alone("("),
        'å' => Letter("द्व"), 'ß' => Letter("द्म"), '¢' => Letter("द्घ"), '›' => Letter("द्र"), '£' => Letter("घ्"),
        '¤' | '‰' => Letter("झ्"), '´' => Letter("झ"), '§' => Letter("ट्ट"), '¶' => Letter("ठ्ठ"), '•' => Letter("ड्ड"),
        'Ý' => Letter("ट्ठ"), 'ª' => Letter("ङ"), 'Í' => Letter("ङ्क"), 'Î' => Letter("ङ्ख"), 'Ë' => Letter("ङ्ग"),
        '‹' => Letter("ङ्घ"), '°' => Letter("ङ्ढ"), 'Ì' => Letter("न्न"), '¡' => Letter("ज्ञ्"), '¿' => Letter("रू"),
        '„' => Letter("ध्र"), 'ˆ' => Letter("फ्"), 'Å' => Letter("हृ"), '©' => Letter("र"), 'ø' => Letter("य्"),
        'Œ' => Letter("त्त्"), 'œ' => Letter("त्र्"), 'Ô' => Letter("क्ष"), 'È' => Letter("ष"),
        _ => return None,
    })
}

/// One syllable as its pieces come in.
#[derive(Default)]
struct Syllable {
    /// The place of its first code.
    from: usize,
    reph: bool,
    before: bool,
    letters: String,
    vowels: String,
    marks: String,
}

impl Syllable {
    fn open(&self) -> bool {
        self.letters.is_empty() || self.letters.ends_with(HALANT)
    }

    fn empty(&self) -> bool {
        self.letters.is_empty() && !self.before && self.vowels.is_empty() && self.marks.is_empty() && !self.reph
    }

    fn sign(&mut self, sign: char) {
        // The letters of the row under it are joined twice with the sign that is drawn under them.
        if sign == 'ृ' && (self.letters.ends_with('ट') || self.letters.ends_with('ठ')) {
            let twice = self.letters.pop().unwrap_or_default();
            self.letters.extend([twice, HALANT, twice]);
            return;
        }
        let onto = if matches!(sign, 'ं' | 'ँ' | 'ः' | 'ऽ') { &mut self.marks } else { &mut self.vowels };
        if !onto.contains(sign) {
            onto.push(sign);
        }
    }

    /// The letter that the arm makes of the one it is drawn on.
    fn arm(&mut self) -> bool {
        const ARMED: [(&str, &str); 8] = [
            ("त्र", "क्र"), ("त्त", "क्त"), ("प्र", "फ्र"), ("प्", "फ्"), ("प", "फ"), ("उ", "ऊ"), ("भ्", "झ्"), ("भ", "झ"),
        ];
        let Some((plain, armed)) = ARMED.iter().find(|(plain, _)| self.letters.ends_with(plain)) else { return false };
        self.letters.truncate(self.letters.len() - plain.len());
        self.letters.push_str(armed);
        true
    }

    fn shown(mut self) -> String {
        let mut out = String::new();
        // Typed over each other, only the larger sign of the two shows.
        for (larger, smaller) in [('ै', 'े'), ('ू', 'ु')] {
            if self.vowels.contains(larger) {
                self.vowels.retain(|c| c != smaller);
            }
        }
        if self.marks.contains('ँ') {
            self.marks.retain(|c| c != 'ं');
        }
        if self.vowels.contains('ा') {
            for (with, joined) in [('े', 'ो'), ('ै', 'ौ')] {
                if self.vowels.contains(with) {
                    self.vowels = joined.to_string();
                }
            }
        }
        const WHOLE: [(&str, &str, &str); 7] = [
            ("अ", "ा", "आ"), ("अ", "ो", "ओ"), ("अ", "ौ", "औ"), ("ए", "े", "ऐ"), ("ए", "ै", "ऐ"), ("इ", "ी", "ई"),
            ("उ", "ू", "ऊ"),
        ];
        if let Some((.., whole)) = WHOLE.iter().find(|(letter, sign, _)| self.letters == *letter && self.vowels == *sign) {
            (self.letters, self.vowels) = ((*whole).to_owned(), String::new());
        }
        if self.reph && self.letters == "इ" {
            (self.letters, self.reph) = ("ई".to_owned(), false);
        }
        if self.reph {
            out.push_str("र्");
        }
        out.push_str(&self.letters);
        if self.before {
            out.push('ि');
        }
        out.push_str(&self.vowels);
        out.push_str(&self.marks);
        out
    }
}

/// What the page shows for the stored `text`. Codes the fonts have no letter for stay as they are.
#[must_use]
pub fn read(text: &str, keys: Keys) -> String {
    let mut out = String::with_capacity(text.len() * 3);
    syllables(text.chars(), keys, |shown, _| out.push_str(shown));
    out
}

/// The same in parts: each goes to `take` with the places of the codes it was made of.
pub fn syllables(text: impl Iterator<Item = char>, keys: Keys, mut take: impl FnMut(&str, Range<usize>)) {
    /// The words that end in the sign itself; behind any other it is a colon, which these fonts have no key for.
    const BREATHED: [&str; 6] = ["पुन", "अत", "प्राय", "क्रमश", "अन्त", "दु"];
    let mut now = Syllable::default();
    let mut word = String::new();
    let mut end = 0;
    let mut close = |now: &mut Syllable, at: usize, last: bool| {
        if !now.empty() {
            let from = now.from;
            let mut shown = std::mem::take(now).shown();
            if last && let Some(before) = shown.strip_suffix('ः') {
                let whole = format!("{word}{before}");
                if !BREATHED.contains(&whole.as_str()) && before != "त" {
                    shown = format!("{before}:");
                }
            }
            word.push_str(&shown);
            take(&shown, from..at);
        }
        if last {
            word.clear();
        }
        now.from = at;
    };
    // What a code shows that is no part of a syllable goes the same way as one, under a letter of its own.
    let alone = |sign: &str, at: usize| Syllable { from: at, letters: sign.to_owned(), ..Syllable::default() };
    for (at, code) in text.enumerate() {
        end = at + 1;
        let Some(piece) = piece(code, keys) else {
            close(&mut now, at, true);
            close(&mut alone(code.encode_utf8(&mut [0; 4]), at), end, true);
            now.from = end;
            continue;
        };
        match piece {
            Piece::Letter(letter) => {
                if !now.open() || !now.vowels.is_empty() {
                    close(&mut now, at, false);
                }
                now.letters.push_str(letter);
            }
            Piece::Before => {
                // Between two halves the sign belongs to the group that goes on.
                if !now.letters.is_empty() && !now.letters.ends_with(HALANT) || now.before {
                    close(&mut now, at, false);
                }
                now.before = true;
            }
            Piece::Stem if now.letters.ends_with(HALANT) => {
                now.letters.pop();
            }
            Piece::Stem => now.sign('ा'),
            Piece::Sign('ः') if now.empty() => {
                close(&mut alone(":", at), end, true);
                now.from = end;
            }
            Piece::Sign(sign) => now.sign(sign),
            Piece::Reph => now.reph = true,
            Piece::Joined("्") => {
                if !now.letters.ends_with(HALANT) {
                    now.letters.push(HALANT);
                }
            }
            Piece::Joined(joined) => {
                if now.letters.ends_with(HALANT) {
                    now.letters.pop();
                }
                now.letters.push_str(joined);
            }
            Piece::Arm => {
                if !now.arm() {
                    close(&mut now, at, false);
                    close(&mut alone("m", at), end, true);
                    now.from = end;
                }
            }
            Piece::Alone(sign) => {
                close(&mut now, at, true);
                close(&mut alone(sign, at), end, true);
                now.from = end;
            }
        }
    }
    close(&mut now, end, true);
}

/// [`syllables`], but for the `plain` codes: those draw the sign that they stand for on any keyboard.
pub fn parted(codes: &[char], keys: Keys, plain: &str, mut take: impl FnMut(&str, Range<usize>)) {
    let mut from = 0;
    for (at, code) in codes.iter().enumerate().chain([(codes.len(), &' ')]) {
        if at < codes.len() && !plain.contains(*code) {
            continue;
        }
        syllables(codes[from..at].iter().copied(), keys, |shown, range| take(shown, range.start + from..range.end + from));
        if at < codes.len() {
            take(code.encode_utf8(&mut [0; 4]), at..at + 1);
        }
        from = at + 1;
    }
}

/// The signs that a font of this kind has in their own places, by what it draws there: some have a minus where the others
/// have a bracket, and a full stop where the others end a sentence.
pub(crate) fn plain(shapes: &Shapes) -> String {
    let is = |c: &char| {
        let Some(rounds) = shapes.get(c).map(|s| &s.rounds).filter(|r| !r.is_empty()) else { return false };
        let (mut x0, mut y0, mut x1, mut y1) = (f64::MAX, f64::MAX, f64::MIN, f64::MIN);
        for (x, y) in rounds.iter().flatten() {
            (x0, y0, x1, y1) = (x0.min(*x), y0.min(*y), x1.max(*x), y1.max(*y));
        }
        let (wide, high) = (x1 - x0, y1 - y0);
        let points: usize = rounds.iter().map(Vec::len).sum();
        match c {
            '-' => high < 0.4 * wide,
            '.' => high < 0.25 && y0.abs() < 0.15,
            '/' => rounds.len() == 1 && points < 8 && wide > 0.1,
            '(' | ')' => rounds.len() == 1 && wide < 0.42 * high,
            '%' => rounds.len() > 3,
            '+' => rounds.len() == 1 && (12..15).contains(&points) && high > 0.2,
            '*' => rounds.len() < 3 && y0 > 0.2,
            '#' => rounds.len() == 2 && points < 40,
            '=' => rounds.len() == 2 && high < 0.6 * wide && points < 12,
            _ => false,
        }
    };
    "-./()%+*#=".chars().filter(is).collect()
}

/// Codes whose letter has an opening or two parts in Latin and not in these fonts, and those where it is the other way round.
const LATIN_OPEN: &str = "bpqDOPQ68";
const LATIN_WHOLE: &str = "kmvzCEGHIMNTVYZ";

/// Whether a font draws Latin letters. Nepali typed for a font that is not there has such shapes, and then none of its
/// signs says what it stands for: a slash is the key of a letter.
fn latin(shapes: &Shapes) -> bool {
    let count = |codes: &str, open: bool| codes.chars().filter_map(|c| shapes.get(&c)).filter(|s| !s.rounds.is_empty() && (s.rounds.len() > 1) == open).count();
    count(LATIN_OPEN, true) + count(LATIN_WHOLE, false) > count(LATIN_OPEN, false) + count(LATIN_WHOLE, true)
}

/// [`plain`] for the font `id` of a document.
pub(crate) fn plain_of(doc: &Doc, id: Id) -> String {
    let object = doc.get(id);
    let Some(dict) = object.dict() else { return String::new() };
    let font = Font::read(doc, dict);
    let shapes = shapes(doc, dict, &font, "-./()%+*#=".chars().chain(LATIN_OPEN.chars()).chain(LATIN_WHOLE.chars()));
    if latin(&shapes) { String::new() } else { plain(&shapes) }
}

/// What the arm makes of a letter, and how the row under a stem is written: groups of two codes and more.
const GROUPS: [(&str, &str); 8] = [
    ("क्र", "qm"), ("क्त", "Qm"), ("फ्र", "k|m"), ("फ्", "Km"), ("फ", "km"), ("ऊ", "pm"), ("झ्", "Em"), ("झ", "em"),
];
const CODES: &str = "qwertyuiop[]\\asdfghjkl;'zxcvbnm,./QWERTYUIOP{}|ASDFGHJKL:\"ZXCVBNM<>?`~1234567890!@#$%^&*()-_=+\
                     «Ø¥÷æÆ±Ö×ÛÜÙ…ÚçåßÙ¢›£¤‰´§¶•ÝªÍÎË‹°Ì¡¿„ˆÅ©øŒœÔéñí";

/// The codes that show as `text`, one syllable or sign, with the font that has those that `has` says; none when it
/// can't be written with them.
#[must_use]
pub fn write(text: &str, keys: Keys, has: impl Fn(char) -> bool) -> Option<String> {
    if text == ":" {
        return has('M').then(|| "M".to_owned());
    }
    if text.chars().all(char::is_whitespace) {
        return text.chars().all(&has).then(|| text.to_owned());
    }
    let mut letters: Vec<(String, String)> = GROUPS.iter().map(|(shown, codes)| ((*shown).to_owned(), (*codes).to_owned())).collect();
    let mut signs: Vec<(char, char)> = Vec::new();
    for code in CODES.chars() {
        match piece(code, keys) {
            Some(Piece::Letter(shown)) => {
                letters.push((shown.to_owned(), code.to_string()));
                // Under a round letter the r has two legs.
                if matches!(shown, "ट" | "ठ" | "ड" | "ढ") {
                    letters.push((format!("{shown}्र"), format!("{code}«")));
                }
                if let Some(whole) = shown.strip_suffix(HALANT) {
                    letters.push((whole.to_owned(), format!("{code}f")));
                }
            }
            Some(Piece::Alone(shown)) if shown == text && has(code) => return Some(code.to_string()),
            Some(Piece::Joined(shown)) if shown != "्" => letters.push((shown.to_owned(), code.to_string())),
            Some(Piece::Sign(sign)) => signs.push((sign, code)),
            _ => {}
        }
    }
    letters.retain(|(_, codes)| codes.chars().all(&has));
    // The longest group that is one shape first, and of two ways the shorter.
    letters.sort_by_key(|(shown, codes)| (std::cmp::Reverse(shown.chars().count()), codes.chars().count()));

    let sign = |c: char| signs.iter().find(|(shown, code)| *shown == c && has(*code)).map(|(_, code)| *code);
    let (reph, rest) = match text.strip_prefix("र्") {
        Some(rest) if rest.starts_with(|c| matches!(c, 'क'..='ह')) => (true, rest),
        _ => (false, text),
    };
    let end = rest.find(|c| matches!(c, 'ा'..='ौ' | 'ं' | 'ँ' | 'ः')).unwrap_or(rest.len());
    let (body, over) = rest.split_at(end);
    let (body, mut tail) = match body {
        "आ" => ("अ", "f".to_owned()),
        "ओ" => ("अ", format!("f{}", sign('े')?)),
        "औ" => ("अ", format!("f{}", sign('ै')?)),
        "ऐ" => ("ए", sign('े')?.to_string()),
        "ई" => ("इ", "{".to_owned()),
        other => (other, String::new()),
    };
    let mut before = String::new();
    let mut over = over.chars().peekable();
    // A letter that is drawn with its u or ri.
    let joined = over.peek().and_then(|c| letters.iter().find(|(shown, _)| *shown == format!("{body}{c}")));
    let codes = if let Some((_, codes)) = joined {
        over.next();
        codes.clone()
    } else {
        spell(body, &letters, &has)?
    };
    let mut marks = String::new();
    for c in over {
        match c {
            'ि' => before.push('l'),
            'ा' => tail.push('f'),
            'ो' => tail.extend(['f', sign('े')?]),
            'ौ' => tail.extend(['f', sign('ै')?]),
            'ं' | 'ँ' | 'ः' => marks.push(sign(c)?),
            c => tail.push(sign(c)?),
        }
    }
    let out = format!("{before}{codes}{tail}{}{marks}", if reph { "{" } else { "" });
    // Only what reads back as it was typed goes on a page; one sign serves as a colon too.
    let same = |text: &str| text.replace('ः', ":");
    (out.chars().all(&has) && same(&read(&out, keys)) == same(text)).then_some(out)
}

/// The codes for a group of letters, whole or half.
fn spell(text: &str, letters: &[(String, String)], has: &impl Fn(char) -> bool) -> Option<String> {
    if text.is_empty() {
        return Some(String::new());
    }
    for (shown, codes) in letters {
        let Some(rest) = text.strip_prefix(shown.as_str()) else { continue };
        // Behind a whole letter comes what joins it or nothing, behind a half one a letter.
        // An r behind a letter hangs under it, and never stands beside its half.
        if (shown.ends_with(HALANT) && (rest.is_empty() || rest.starts_with('र'))) || (!rest.is_empty() && !shown.ends_with(HALANT) && !rest.starts_with(HALANT)) {
            continue;
        }
        if let Some(rest) = spell(rest, letters, has) {
            return Some(format!("{codes}{rest}"));
        }
        // A letter with no half of its own has the sign under it.
        if let Some(rest) = text[shown.len()..].strip_prefix(HALANT)
            && !rest.starts_with('र') && has('\\') && let Some(rest) = spell(rest, letters, has)
        {
            return Some(format!("{codes}\\{rest}"));
        }
    }
    None
}

/// Common words, by which the right keys show.
const WORDS: &str = "र छ हो यो को मा ले लाई बाट पनि गर्ने गरेको भएको हुने तथा वा अनुसार हुन नेपाल सरकार कार्यालय विभाग मन्त्रालय \
    कर्मचारी समिति विवरण सम्बन्धी आवश्यक व्यवस्था कार्य विकास सेवा सुविधा शिक्षा प्रयोग आर्थिक वर्ष सदस्य अध्यक्ष काठमाडौं \
    नियम ऐन दफा गरी भई गर्न गरिएको रहेको भन्ने तर यस त्यस अन्य एक दुई तीन कुनै सबै पछि अघि मिति नाम ठेगाना सूची \
    सूचना रकम रुपैयाँ जम्मा कुल मूल्य भूमि भूमिका पूर्व पूर्ण मुख्य सुरक्षा सुधार सुरु कानुन अनुमति अनुभव नियुक्ति पुस्तक \
    समूह दूर रूप रूपमा गुणस्तर बुधबार शुक्रबार जिल्ला नगरपालिका गाउँपालिका प्रदेश संघीय संविधान राष्ट्रिय जनता देश समय काम \
    जना प्रतिशत बैंक ऋण ब्याज खाता लेखा परीक्षण प्रतिवेदन कार्यक्रम योजना बजेट राजस्व कर खर्च आय स्वीकृत निर्णय प्रमाण पत्र \
    विद्यालय विश्वविद्यालय स्वास्थ्य अस्पताल महिला बालबालिका किसान कृषि पानी बाटो घर मानिस साथै द्वारा बीच भने गर्नु हुन्छ \
    थियो गरे भए हामी म तपाईं उनी आफ्नो नयाँ पुरानो ठूलो सानो राम्रो पहिलो दोस्रो";

/// What a font's text says about its keys.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Found {
    pub keys: Keys,
    /// The text's words, how many read as common ones, and how many different ones those are.
    pub words: usize,
    pub common: usize,
    pub different: usize,
}

impl Found {
    /// Whether the text is Nepali in one of these fonts, whatever the font calls itself.
    #[must_use]
    pub fn sure(self) -> bool {
        self.different >= 3 && self.common * 12 >= self.words
    }
}

/// The keys by which most of `text` reads as words. `named` are the ones its font's name speaks for: they stay where
/// the text can't tell.
#[must_use]
pub fn keys(text: &str, named: Option<Keys>) -> Found {
    // One letter alone reads as a word in English text too.
    let known: HashSet<&str> = WORDS.split_whitespace().filter(|word| word.chars().count() > 2).collect();
    // What is Nepali already says nothing about the Latin letters and digits beside it.
    let words: Vec<&str> = text.split_whitespace().filter(|word| !word.contains(|c| matches!(c, '\u{900}'..='\u{97f}'))).collect();
    let start = named.unwrap_or(PREETI);
    let mut best: Option<(Found, i64)> = None;
    for (digits, u) in [(false, false), (true, false), (false, true), (true, true)] {
        let keys = Keys { plain_digits: start.plain_digits != digits, long_u_first: start.long_u_first != u };
        let mut different = HashSet::new();
        let mut common = 0;
        // Digits in the middle of words, and numbers that read as words: the other row is the right one.
        let mut wrong = 0;
        for word in &words {
            let shown = read(word, keys);
            let all: Vec<char> = shown.chars().collect();
            let digit = |c: char| ('०'..='९').contains(&c);
            let letter = |c: char| ('\u{901}'..='\u{963}').contains(&c);
            let core = word.trim_matches(['.', ',', '-', '÷', ';', ':', '=', 'M']);
            let number = core.chars().count() > 1 && core.chars().all(|c| row(c).is_some());
            wrong += usize::from(all.windows(2).any(|w| digit(w[0]) && letter(w[1]) || letter(w[0]) && digit(w[1])) || number && !all.iter().any(|c| digit(*c)));
            if let Some(known) = known.get(shown.trim_matches(['।', ',', ':', '(', ')'])) {
                common += 1;
                different.insert(*known);
            }
        }
        let found = Found { keys, words: words.len(), common, different: different.len() };
        let score = i64::try_from(common).unwrap_or(0) - i64::try_from(wrong).unwrap_or(0);
        if best.is_none_or(|best| score > best.1) {
            best = Some((found, score));
        }
    }
    best.map(|b| b.0).unwrap_or(Found { keys: start, words: 0, common: 0, different: 0 })
}

/// How many of `text`'s words have a sign in them that no Latin word has there, but these fonts' words often do.
#[must_use]
pub fn odd(text: &str) -> usize {
    let sign = |c: char| matches!(c, ']' | '[' | '{' | '}' | '\\' | '|' | ';');
    let odd = |word: &&str| word.chars().any(char::is_alphabetic) && word.trim_matches(['[', '{', ']', '}', ';']).contains(sign);
    text.split_whitespace().filter(odd).count()
}

/// The keys of the font `id` of a document, by what is written with it on the pages at its start.
pub(crate) fn of(doc: &Doc, id: Id) -> Option<Keys> {
    let object = doc.get(id);
    let name = object.dict()?.get("BaseFont").and_then(Obj::name).map(|n| String::from_utf8_lossy(n).into_owned()).unwrap_or_default();
    let named = named(&name);
    let said = doc.said();
    let own = said.by_font.get(&Some(id)).map_or("", String::as_str);
    let found = keys(own, named);
    if found.sure() {
        return Some(found.keys);
    }
    let beside = || said.by_font.values().any(|text| keys(text, None).sure());
    named.or_else(|| (odd(own) * 3 >= found.words.max(1) && beside()).then_some(found.keys))
}

/// What the first pages say, as the codes tell it: in each font, and altogether.
#[derive(Default)]
pub(crate) struct Said {
    pub by_font: HashMap<Option<Id>, String>,
    pub all: String,
}

/// Reads the first pages.
pub(crate) fn said(doc: &Doc) -> Said {
    const PAGES: usize = 12;
    let mut out = Said::default();
    for page in doc.pages().iter().take(PAGES) {
        let page = letters(doc, page);
        spoken(&page, |font, text| {
            out.by_font.entry(page.fonts[font].resource.id()).or_default().push_str(text);
            out.all.push_str(text);
        });
    }
    out
}

/// Tells the letters of a page with the font of each, and a space where one stands apart.
pub(crate) fn spoken(page: &Letters, mut tell: impl FnMut(usize, &str)) {
    let (mut line, mut end) = (f64::MIN, 0.0);
    for l in &page.all {
        if (l.y - line).abs() > 1.0 || l.x > end + 0.12 * l.size {
            tell(l.font, " ");
        }
        // A space that is taken back at once is none.
        if l.dx.abs() > 0.02 * l.size || !page.says(l).trim().is_empty() {
            tell(l.font, page.says(l));
        }
        (line, end) = (l.y, l.x + l.dx);
    }
}

/// The keys of a font by its name. The six letters and the plus of one whose unused letters were left out don't count.
#[must_use]
pub fn named(name: &str) -> Option<Keys> {
    const SHIFTED: [&str; 8] =
        ["preeti", "kantipur", "sagarmatha", "ganess", "ganesh", "aakriti", "navjeevan", "shreenath"];
    const PLAIN: [&str; 4] = ["himal", "pcsnepali", "suryodaya", "mercantile"];
    let name = name.rsplit('+').next().unwrap_or(name);
    let name: String = name.chars().filter(|c| c.is_alphanumeric()).collect::<String>().to_ascii_lowercase();
    if SHIFTED.iter().any(|known| name.contains(known)) {
        return Some(PREETI);
    }
    // Himalb, Himall and Jagahimali have their digits elsewhere than Himali, whose names theirs are like.
    let like_himali = name.contains("himal") && (name.contains("jagahimal") || !name.contains("himali"));
    if like_himali || name.contains("himchuli") || name.contains("amritkuruti") {
        return Some(PREETI);
    }
    if name.contains("bishall") {
        return Some(Keys { plain_digits: true, long_u_first: true });
    }
    PLAIN.iter().any(|known| name.contains(known)).then_some(HIMALI)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_font_that_says_nepali_itself_is_no_old_one() {
        let text = "नेपाल सरकार र काठमाडौं को शिक्षा 2083 12,000 नेपाल सरकार विद्यालय 15 3";
        let found = keys(text, None);
        assert!(!found.sure(), "{found:?}");
        assert!(keys("g]kfn ;/sf/ / sf7df8f}+ sf] lzIff @)*# ljBfno", None).sure());
    }

    #[test]
    fn words_read_as_they_are_drawn() {
        for (stored, shown) in [
            ("g]kfn", "नेपाल"), (";/sf/", "सरकार"), ("sf7df8f}+", "काठमाडौं"), ("lzIff", "शिक्षा"),
            ("ljBfno", "विद्यालय"), ("cy{tGq", "अर्थतन्त्र"), ("k|ltlqmof", "प्रतिक्रिया"), ("lgo'lQm", "नियुक्ति"),
            ("kmfud", "फागम"), ("cf]", "ओ"), ("PP]", "एऐ"), ("O{Zj/", "ईश्वर"), (";d\"x", "समूह"), ("/fi6«", "राष्ट्र"),
            ("k\"0f{", "पूर्ण"), ("a'emfpg]", "बुझाउने"), ("k'mn", "फुल"), (";+:yf", "संस्था"), ("lglZrt", "निश्चित"),
            ("@)*#÷!@", "२०८३/१२"), ("d'VotM", "मुख्यतः"), ("sfo{", "कार्य"), ("pmhf{", "ऊर्जा"), ("cGtMz'Ns", "अन्तःशुल्क"), ("kbM kmf]gM", "पद: फोन:"), ("k'gM", "पुनः"), ("5\\", "छ्"),
            ("lrl§", "चिट्टि"), ("tYofÍ", "तथ्याङ्क"), ("ljåfg\\", "विद्वान्"), ("s'/f:", "कुरास्"),
            ("pxf+Fn]", "उहाँले"), ("a}]+s", "बैंक"), ("k|mfG;", "फ्रान्स"), ("a'Emg]", "बुझ्ने"), ("bf]xf]¥ofpg'", "दोहोर्\u{200d}याउनु"),
        ] {
            assert_eq!(read(stored, PREETI), shown, "{stored}");
        }
    }

    #[test]
    fn himali_has_its_digits_where_preeti_has_letters() {
        for (stored, shown) in [("2083", "२०८३"), ("sf&df*f}+", "काठमाडौं"), ("ljj/)f", "विवरण"), ("hgfp¤%", "जनाउँछ")] {
            assert_eq!(read(stored, HIMALI), shown, "{stored}");
        }
    }

    #[test]
    fn what_is_typed_is_written_as_the_font_does() {
        let line = |text: &str, keys: Keys| {
            let parts = unicode_segmentation::UnicodeSegmentation::graphemes(text, true);
            parts.map(|part| write(part, keys, |_| true).ok_or_else(|| part.to_owned())).collect::<Result<String, _>>()
        };
        for word in WORDS.split_whitespace().chain(["राष्ट्र", "विद्यालय", "क्रान्ति", "झ्याल", "ईश्वर", "ऐन", "औषधि", "अन्तःशुल्क", "रुपैयाँ", "हृदय",
            "ट्रक", "छ्", "उद्घाटन", "श्रीमान्", "ज्ञान", "२०८३", "।", "वार्षिक", "नियुक्ति", "द्वारा", "ऋण"])
        {
            for keys in [PREETI, HIMALI] {
                let codes = line(word, keys);
                assert_eq!(codes.map(|codes| read(&codes, keys)).as_deref(), Ok(word));
            }
        }
        assert_eq!(line("नेपाल सरकार", PREETI).as_deref(), Ok("g]kfn ;/sf/"));
        assert_eq!(line("प्रक्रिया राष्ट्र", PREETI).as_deref(), Ok("k|lqmof /fi6«"));
        assert_eq!(write("A", PREETI, |_| true), None);
        assert_eq!(write("क", PREETI, |c| c != 's'), Some("Sf".into()), "the half letter and its stem");
        assert_eq!(write("ट", PREETI, |c| c != '6'), None);
    }

    /// What ../fonts draws where one of these fonts is missing is what is read here.
    #[test]
    fn the_stand_ins_draw_what_is_read() {
        let mut checked = 0;
        for line in include_str!("../../fonts/letters.txt").lines().filter(|line| !line.starts_with('#')) {
            let parts: Vec<&str> = line.split(" | ").collect();
            if !matches!(parts[0], "letter" | "alone" | "sign") {
                continue;
            }
            let shown = parts[1].replace('~', "\u{200d}");
            for (codes, keys) in [(parts[2], PREETI), (parts[3], HIMALI)] {
                for code in codes.split(',').filter(|code| *code != "-") {
                    let code = u32::from_str_radix(code, 16).ok().and_then(char::from_u32).unwrap();
                    // A sign stands on a letter; the one of breath is read as a colon behind most words.
                    let (typed, want) = if parts[0] == "sign" { (format!("s{code}"), format!("क{shown}")) } else { (code.to_string(), shown.clone()) };
                    if shown != "ः" {
                        assert_eq!(read(&typed, keys), want, "{code}");
                        checked += 1;
                    }
                }
            }
        }
        assert!(checked > 250, "{checked}");
        for line in include_str!("../../fonts/30-andromeda-old-nepali.conf").lines().filter(|line| line.contains("<alias")) {
            let names: Vec<&str> = line.split("<family>").skip(1).filter_map(|name| name.split('<').next()).collect();
            let [missing, instead] = names[..] else { panic!("{line}") };
            assert!(named(missing).is_some() && named(missing) == named(instead), "{line}");
        }
    }

    #[test]
    fn the_keys_show_in_the_words() {
        // The short u and the long one the wrong way round.
        let found = keys(r#"cg";f/ ;"ljwf ;'rgf ;d'x sfof{no !@"#, None);
        assert_eq!(found.keys, Keys { plain_digits: false, long_u_first: true });
        assert_eq!(found.common, 5);
        assert!(found.sure());
        assert_eq!(keys("sf&df*f}+ g]kfn", Some(PREETI)).keys, HIMALI);
        assert_eq!(keys("g]kfn 2083", Some(HIMALI)).keys, HIMALI);
        assert!(!keys("The quick brown fox jumps over the lazy dog, as it does", None).sure());
    }

    #[test]
    fn a_font_is_known_by_its_name() {
        assert_eq!(named("ABCDEF+Preeti"), Some(PREETI));
        assert_eq!(named("FONTASY_HIMALI_TT"), Some(HIMALI));
        assert_eq!(named("PCS NEPALI"), Some(HIMALI));
        assert_eq!(named("ABCDEF+JagahimalBold"), Some(PREETI));
        assert_eq!(named("Himalb"), Some(PREETI));
        assert_eq!(named("ABCDEF+Arial"), None);
    }
}
