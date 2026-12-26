//! Text of the Nepali fonts from before Unicode. Preeti, Kantipur, Himali and their kin draw Devanagari in the places
//! of Latin letters, so a file says "g]kfn" where the page shows "नेपाल". Here it is turned into what the page shows.
//!
//! They share the letters of the Nepali typewriter and differ in the number row and in a few signs. The vowel sign i
//! stands before its letter, the r over a letter after it, and a letter with no stem of its own is a half one with the
//! sign aa: so a syllable is gathered piece by piece and written in Unicode's order.

use std::collections::HashSet;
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
        '+' => Sign('ं'), 'F' => Sign('ँ'), 'M' => Sign('ः'),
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
        'Œ' => Letter("त्त्"), 'œ' => Letter("त्र्"), 'Ô' => Letter("क्ष"),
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
    let words: Vec<&str> = text.split_whitespace().collect();
    let start = named.unwrap_or(PREETI);
    let mut best: Option<Found> = None;
    for (digits, u) in [(false, false), (true, false), (false, true), (true, true)] {
        let keys = Keys { plain_digits: start.plain_digits != digits, long_u_first: start.long_u_first != u };
        let mut different = HashSet::new();
        let mut common = 0;
        for word in &words {
            if let Some(known) = known.get(read(word, keys).trim_matches(['।', ',', ':', '(', ')'])) {
                common += 1;
                different.insert(*known);
            }
        }
        let found = Found { keys, words: words.len(), common, different: different.len() };
        if best.is_none_or(|best| found.common > best.common) {
            best = Some(found);
        }
    }
    best.unwrap_or(Found { keys: start, words: 0, common: 0, different: 0 })
}

/// How many of `text`'s words have a sign in them that no Latin word has there, but these fonts' words often do.
#[must_use]
pub fn odd(text: &str) -> usize {
    let sign = |c: char| matches!(c, ']' | '[' | '{' | '}' | '\\' | '|' | ';');
    let odd = |word: &&str| word.chars().any(char::is_alphabetic) && word.trim_matches(['[', '{', ']', '}', ';']).contains(sign);
    text.split_whitespace().filter(odd).count()
}

/// The keys of a font by its name. The six letters and the plus of one whose unused letters were left out don't count.
#[must_use]
pub fn named(name: &str) -> Option<Keys> {
    const SHIFTED: [&str; 8] =
        ["preeti", "kantipur", "sagarmatha", "ganess", "ganesh", "aakriti", "navjeevan", "shreenath"];
    const PLAIN: [&str; 3] = ["himal", "pcsnepali", "suryodaya"];
    let name = name.rsplit('+').next().unwrap_or(name);
    let name: String = name.chars().filter(|c| c.is_alphanumeric()).collect::<String>().to_ascii_lowercase();
    if SHIFTED.iter().any(|known| name.contains(known)) {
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
        assert_eq!(named("ABCDEF+Arial"), None);
    }
}
