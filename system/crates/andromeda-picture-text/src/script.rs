//! Which script a line looks written in, from what the fast Latin reader made of it: it has no letters for Devanagari
//! and Cyrillic and only some for Chinese and Japanese, so their lines must not pass as Latin text.

use crate::picture::Picture;
use crate::recognize::unspaced;

/// Devanagari words hang from one stroke, which fills a row of the upper part of the line.
const HEADLINE: f32 = 0.75;
/// The fast reader is rarely this unsure of Latin text, and always so of Devanagari.
const LOST: f32 = 0.8;
/// Cyrillic read with Latin letters is this unsure or less.
const DOUBTFUL: f32 = 0.99;
/// So many lines of a script make it the picture's, and a weaker sign enough for the next ones.
const SETTLED: u32 = 2;

#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub enum Script {
    Latin,
    ChineseJapanese,
    Devanagari,
    Cyrillic,
}

impl Script {
    /// The scripts with a model of their own beside the Latin one.
    pub const OTHERS: [Self; 3] = [Self::ChineseJapanese, Self::Devanagari, Self::Cyrillic];

    /// The model's name.
    pub fn name(self) -> &'static str {
        match self {
            Self::Latin => "latin",
            Self::ChineseJapanese => "chinese-japanese",
            Self::Devanagari => "devanagari",
            Self::Cyrillic => "cyrillic",
        }
    }

    /// Whether `c` is a letter only this script has.
    pub fn owns(self, c: char) -> bool {
        match self {
            Self::Latin => c.is_ascii_alphabetic(),
            Self::ChineseJapanese => unspaced(c) && c.is_alphabetic(),
            Self::Devanagari => matches!(c, '\u{900}'..='\u{97f}'),
            Self::Cyrillic => matches!(c, '\u{400}'..='\u{52f}'),
        }
    }
}

/// The lines of a picture that looked like Devanagari or Cyrillic so far.
#[derive(Clone, Copy, Debug, Default)]
pub struct Seen {
    pub devanagari: u32,
    pub cyrillic: u32,
}

/// The largest share of the line's inked columns that one row of its upper part covers.
pub fn headline(line: &Picture) -> f32 {
    let grey: Vec<u8> = line
        .data
        .as_chunks::<3>()
        .0
        .iter()
        .map(|p| ((u32::from(p[0]) * 29 + u32::from(p[1]) * 150 + u32::from(p[2]) * 77) >> 8) as u8)
        .collect();
    let threshold = split(&grey);
    let dark = grey.iter().filter(|&&v| v <= threshold).count();
    // The ink is the smaller part, dark on light or light on dark.
    let dark_ink = dark * 2 <= grey.len();
    let ink: Vec<bool> = grey.iter().map(|&v| (v <= threshold) == dark_ink).collect();
    let columns: Vec<usize> = (0..line.width).filter(|&x| (0..line.height).any(|y| ink[y * line.width + x])).collect();
    if columns.len() < 4 {
        return 0.0;
    }
    let covered = |y: usize| columns.iter().filter(|&&x| ink[y * line.width + x]).count();
    let most = (0..line.height * 3 / 5).map(covered).max().unwrap_or(0);
    most as f32 / columns.len() as f32
}

/// The grey that parts the values into the two groups furthest apart (Otsu).
fn split(grey: &[u8]) -> u8 {
    let mut counts = [0u32; 256];
    for &value in grey {
        counts[usize::from(value)] += 1;
    }
    let total: f64 = counts.iter().zip(0u32..).map(|(&n, v)| f64::from(n) * f64::from(v)).sum();
    let (mut below, mut sum, mut best, mut at) = (0.0, 0.0, 0.0, 0);
    for (value, &count) in (0u8..=255).zip(&counts) {
        below += f64::from(count);
        sum += f64::from(count) * f64::from(value);
        let above = grey.len() as f64 - below;
        if below == 0.0 || above == 0.0 {
            continue;
        }
        let apart = below * above * (sum / below - (total - sum) / above).powi(2);
        if apart > best {
            (best, at) = (apart, value);
        }
    }
    at
}

/// A word as Latin text is not written and Cyrillic read as Latin is: a capital after a small letter ("`KypHan`"), the
/// digit that stands for Ze before small letters ("3akpbITb"), or a Greek capital.
fn odd(word: &str) -> bool {
    let chars: Vec<char> = word.chars().collect();
    let capital_inside = chars.windows(2).any(|w| w[0].is_lowercase() && w[1].is_uppercase());
    let ze = chars.first() == Some(&'3') && chars.iter().skip(1).take(2).any(|c| c.is_lowercase());
    capital_inside || ze || chars.iter().any(|c| matches!(c, '∏' | 'Π' | 'Φ' | 'Γ' | 'Λ'))
}

/// The odd words among those with two letters or more, and how many those are.
fn odd_words(text: &str) -> (usize, usize) {
    let words = text.split_whitespace().filter(|w| w.chars().filter(|c| c.is_alphabetic()).count() >= 2);
    words.fold((0, 0), |(odd_ones, all), word| (odd_ones + usize::from(odd(word)), all + 1))
}

pub fn guess(text: &str, confidence: f32, headline: f32, seen: Seen) -> Script {
    let letters = text.chars().filter(|c| !c.is_whitespace()).count();
    let chinese = text.chars().filter(|&c| Script::ChineseJapanese.owns(c)).count();
    let mostly_chinese = chinese * 2 >= letters && chinese > 0;
    if confidence < LOST && ((headline >= HEADLINE && !mostly_chinese) || seen.devanagari >= SETTLED) {
        return Script::Devanagari;
    }
    // One such character alone, unsure, is as likely an icon.
    if mostly_chinese && (chinese >= 2 || confidence >= 0.9) {
        return Script::ChineseJapanese;
    }
    let (odd_ones, all) = odd_words(text);
    if confidence < DOUBTFUL && odd_ones > 0 && (odd_ones * 5 >= all * 2 || seen.cyrillic >= SETTLED) {
        return Script::Cyrillic;
    }
    Script::Latin
}

#[cfg(test)]
mod tests {
    use super::*;

    fn looks(text: &str, confidence: f32) -> Script {
        guess(text, confidence, 0.5, Seen::default())
    }

    #[test]
    fn what_the_fast_reader_makes_of_other_scripts_does_not_pass_as_latin() {
        // What it read on the test pages.
        for text in ["3akpbITb OKHO", "HacTpoÑkn", "∏eyaTb", "CoxpaHITb Kak..."] {
            assert_eq!(looks(text, 0.89), Script::Cyrillic, "{text}");
        }
        assert_eq!(looks("另存为…剪切历史记录", 1.0), Script::ChineseJapanese);
        assert_eq!(looks("少卜7一夕切b取n少夕又一夕設定", 0.7), Script::ChineseJapanese);
        assert_eq!(guess("gHt", 0.36, 0.9, Seen::default()), Script::Devanagari);
    }

    #[test]
    fn latin_text_stays_latin() {
        for (text, confidence) in [
            ("Alles auswählen", 0.98),
            ("Get the iPhone 17 today at 3pm", 0.97),
            ("if (line.startsWith('#')) return;", 0.93),
            ("getElementById", 1.0),
            ("口", 0.5),
            ("", 0.0),
        ] {
            assert_eq!(looks(text, confidence), Script::Latin, "{text}");
        }
        // An underline or a table's rule is no headline where the reading is sure.
        assert_eq!(guess("TOTAL", 0.99, 1.0, Seen::default()), Script::Latin);
    }

    #[test]
    fn a_script_the_picture_has_takes_a_weaker_sign() {
        let seen = Seen { devanagari: 2, cyrillic: 2 };
        assert_eq!(guess("o5R", 0.3, 0.6, seen), Script::Devanagari);
        assert_eq!(guess("Menu of the BwA day", 0.9, 0.5, seen), Script::Cyrillic);
        assert_eq!(guess("Menu of the BwA day", 0.9, 0.5, Seen::default()), Script::Latin);
    }

    #[test]
    fn a_stroke_across_the_top_is_a_headline() {
        // Three letters like an L, with and without a bar across their tops, dark on light and light on dark.
        for (ink, paper) in [(0u8, 255u8), (255, 0)] {
            let draw = |bar: bool| {
                let (width, height) = (40, 20);
                let data = (0..width * height)
                    .flat_map(|i| {
                        let (x, y) = (i % width, i / width);
                        let in_letter = (4..36).contains(&x) && (x - 4) % 12 < 8;
                        let post = in_letter && (x - 4) % 12 < 2 && (4..16).contains(&y);
                        let foot = in_letter && y == 15;
                        let across = bar && y == 4 && (4..36).contains(&x);
                        [if post || foot || across { ink } else { paper }; 3]
                    })
                    .collect();
                Picture { width, height, data }
            };
            assert!(headline(&draw(true)) > 0.9, "{ink}");
            assert!(headline(&draw(false)) < 0.5, "{ink}");
        }
    }
}
