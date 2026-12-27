//! Recognition: the reader's input from a line cut out of the picture, and its output as text with the places of the
//! words.

use crate::picture::Picture;

/// The height every reader takes a line at.
pub const HEIGHT: usize = 48;
const NARROWEST: usize = 320;
const WIDEST: usize = 3200;

pub struct Input {
    pub width: usize,
    /// Columns that hold the line; the rest is padding.
    pub used: usize,
    /// Three planes of `HEIGHT` rows.
    pub data: Vec<f32>,
}

pub fn input(line: &Picture) -> Input {
    let ratio = line.width as f32 / line.height as f32;
    let width = ((HEIGHT as f32 * ratio) as usize).clamp(NARROWEST, WIDEST);
    let used = ((HEIGHT as f32 * ratio).ceil() as usize).clamp(1, width);
    let resized = line.resize(used, HEIGHT);
    let mut data = vec![0.0; 3 * HEIGHT * width];
    for (c, plane) in data.chunks_exact_mut(HEIGHT * width).enumerate() {
        for (out, row) in plane.chunks_exact_mut(width).zip(resized.data.chunks_exact(used * 3)) {
            for (out, pixel) in out.iter_mut().zip(row.as_chunks::<3>().0) {
                *out = f32::from(pixel[c]) / 127.5 - 1.0;
            }
        }
    }
    Input { width, used, data }
}

/// A word: its bytes in the text, and where it starts and ends along the line, as fractions of the line.
#[derive(Clone, Debug, PartialEq)]
pub struct Word {
    pub start: usize,
    pub end: usize,
    pub from: f32,
    pub to: f32,
}

#[derive(Clone, Debug, Default, PartialEq)]
pub struct Decoded {
    pub text: String,
    /// The mean probability of its characters, 0 without any.
    pub confidence: f32,
    pub words: Vec<Word>,
}

/// Chinese characters and kana, which are written without spaces.
pub fn unspaced(c: char) -> bool {
    matches!(u32::from(c), 0x3000..=0x30ff | 0x3400..=0x9fff | 0xf900..=0xfaff | 0xff00..=0xff60)
}

/// The likeliest class of each step, repeats and blanks taken out. Class 0 is the blank, then `keys`, then the space.
fn characters<'a>(scores: &[f32], keys: &'a [String]) -> (Vec<(&'a str, usize)>, f32) {
    let classes = keys.len() + 2;
    let mut found = Vec::new();
    let mut sum = 0.0;
    let mut previous = 0;
    for (step, row) in scores.chunks_exact(classes).enumerate() {
        let (mut best, mut value) = (0, row[0]);
        for (class, &score) in row.iter().enumerate().skip(1) {
            if score > value {
                (best, value) = (class, score);
            }
        }
        if best != 0 && best != previous {
            found.push((keys.get(best - 1).map_or(" ", String::as_str), step));
            sum += value;
        }
        previous = best;
    }
    let confidence = if found.is_empty() { 0.0 } else { sum / found.len() as f32 };
    (found, confidence)
}

/// `scores`: for each step a probability of each of the `keys.len() + 2` classes, over an input `width` columns wide of
/// which `used` hold the line. A word's edges lie on the space between two words, or halfway between two characters
/// that each stand alone.
pub fn decode(scores: &[f32], keys: &[String], width: usize, used: usize) -> Decoded {
    let (found, confidence) = characters(scores, keys);
    let step = width as f32 / (scores.len() / (keys.len() + 2)).max(1) as f32;
    let at = |t: usize| ((t as f32 + 0.5) * step / used as f32).clamp(0.0, 1.0);

    let mut text = String::new();
    let mut words: Vec<Word> = Vec::new();
    // Where the word that runs began in the text, its left edge, and its last character's place and kind.
    let mut open: Option<usize> = None;
    let (mut from, mut last, mut alone) = (0.0, 0.0, false);
    for (symbol, t) in found {
        let here = at(t);
        if symbol.trim().is_empty() {
            if let Some(start) = open.take() {
                words.push(Word { start, end: text.len(), from, to: here });
            }
            from = here;
            if !text.is_empty() {
                text.push_str(symbol);
            }
            continue;
        }
        let stands_alone = symbol.chars().next().is_some_and(unspaced);
        if let Some(start) = open
            && (stands_alone || alone)
        {
            let edge = f32::midpoint(last, here);
            words.push(Word { start, end: text.len(), from, to: edge });
            open = None;
            from = edge;
        }
        open.get_or_insert(text.len());
        text.push_str(symbol);
        (last, alone) = (here, stands_alone);
    }
    if let Some(start) = open {
        words.push(Word { start, end: text.len(), from, to: 1.0 });
    }
    text.truncate(text.trim_end().len());
    Decoded { text, confidence, words }
}

#[cfg(test)]
mod tests {
    use super::*;

    /// One step for each character of `said`, `-` the blank, over a line that fills the whole input.
    fn said(said: &str) -> Decoded {
        let keys: Vec<String> = ["a", "b", "中", "文"].map(Into::into).into();
        let classes = keys.len() + 2;
        let mut scores = vec![0.0; said.chars().count() * classes];
        for (step, c) in said.chars().enumerate() {
            let class = match c {
                '-' => 0,
                ' ' => classes - 1,
                c => keys.iter().position(|k| k.starts_with(c)).unwrap() + 1,
            };
            scores[step * classes + class] = 0.5;
        }
        let width = said.chars().count() * 8;
        decode(&scores, &keys, width, width)
    }

    fn words(line: &Decoded) -> Vec<&str> {
        line.words.iter().map(|w| &line.text[w.start..w.end]).collect()
    }

    #[test]
    fn repeats_and_blanks_fall_out_and_words_part_at_the_spaces() {
        let line = said(" aa-a  bb- ");
        assert_eq!((line.text.as_str(), words(&line)), ("aa b", vec!["aa", "b"]));
        assert!((line.confidence - 0.5).abs() < 1e-6);
        let [first, second] = &line.words[..] else { panic!("{line:?}") };
        // Neighbours may meet on the space between them.
        assert!(first.from < first.to && first.to <= second.from && second.from < second.to, "{line:?}");
        assert!(second.to <= 1.0);
        assert_eq!(said("----"), Decoded::default());
    }

    #[test]
    fn each_chinese_character_is_a_word_and_its_bytes_are_counted() {
        let line = said("ab中-文a");
        assert_eq!(words(&line), ["ab", "中", "文", "a"]);
        assert_eq!(line.words[1].start..line.words[1].end, 2..5);
        assert!(line.words.windows(2).all(|w| w[0].to <= w[1].from), "{line:?}");
    }
}
