//! Words in Devanagari on a page: poppler tells where its letters stand, and the engine reads from the fonts what they
//! are ([`andromeda_pdf::indic`]), since what a file says of them is often wrong.

use crate::old::Shown;
use crate::select::{Area, join};
use andromeda_pdf::indic::Words;

/// The scripts of India and Nepal.
pub(crate) fn indic(c: char) -> bool {
    ('\u{900}'..'\u{e00}').contains(&c)
}

/// Whether it stands on, under or beside a letter of theirs.
fn sign(c: char) -> bool {
    indic(c) && matches!(u32::from(c) % 0x80, 0x00..=0x03 | 0x3a..=0x3c | 0x3e..=0x4f | 0x55..=0x57 | 0x62 | 0x63)
}

/// A page's letters with its words in place of what the file says of them.
pub struct Placed {
    pub shown: Shown,
    /// Which of the letters it was given each of them is; none for those of `words`.
    pub was: Vec<Option<usize>>,
}

/// Puts `words` in the place of the letters under them, and takes out the spaces that poppler reads into words: most vowel
/// signs have no width of their own, so the letter after one seems to begin a new word ("हरे क"). A real space is about
/// twice as wide as the widest of these.
pub fn place(codes: &[char], boxes: &[Area], words: &Words) -> Placed {
    const NARROW: f64 = 0.105; // of the line's height: up to 0.08 inside words, from 0.13 on between them
    let under = under(codes, boxes, words);
    let words = &words.all;
    let signs = codes.iter().any(|c| sign(*c));
    let false_space = |i: usize| {
        let (Some(before), Some(after)) = (i.checked_sub(1), (i + 1 < codes.len()).then_some(i + 1)) else { return false };
        if !codes[i].is_whitespace() {
            return false;
        }
        match (under[before], under[after]) {
            (Some(a), Some(b)) => a == b,
            _ => {
                let [x0, y0, x1, y1] = boxes[i];
                signs && codes[i] == ' ' && indic(codes[before]) && indic(codes[after]) && y1 > y0 && x1 - x0 < NARROW * (y1 - y0)
            }
        }
    };
    let mut areas: Vec<Option<Area>> = vec![None; words.len()];
    for (at, area) in under.iter().zip(boxes) {
        if let Some(at) = at {
            areas[*at] = Some(areas[*at].map_or(*area, |a| join(a, *area)));
        }
    }
    let mut shown = Shown { text: String::new(), boxes: Vec::with_capacity(codes.len()), starts: Vec::with_capacity(codes.len()) };
    let mut was = Vec::with_capacity(codes.len());
    for (i, c) in codes.iter().enumerate() {
        if let Some(at) = under[i] {
            // The whole word stands where its first letter did.
            let Some(whole) = areas[at].take() else { continue };
            let space = words[at].syllables.iter().all(|s| s.0.trim().is_empty());
            if space && shown.text.ends_with(char::is_whitespace) {
                continue;
            }
            // Words set close, with a space that poppler doesn't see.
            if words[at].apart
                && shown.text.chars().next_back().is_some_and(|c| !c.is_whitespace())
                && let (Some(last), Some((_, next))) = (shown.boxes.last(), words[at].syllables.first())
                && !words[at].upright && last[1] < next[3] && last[3] > next[1] && last[2] <= next[2]
            {
                let area = [last[2], whole[1], next[0].max(last[2]), whole[3]];
                shown.text.push(' ');
                shown.boxes.push(area);
                shown.starts.push(true);
                was.push(None);
            }
            for (said, own) in &words[at].syllables {
                // As tall as poppler has the letters beside it.
                let area = if words[at].upright { [whole[0], own[1], whole[2], own[3]] } else { [own[0], whole[1], own[2], whole[3]] };
                for (k, c) in said.chars().enumerate() {
                    shown.text.push(c);
                    shown.boxes.push(area);
                    was.push(None);
                    shown.starts.push(k == 0);
                }
            }
        } else if !false_space(i) && !(codes[i] == ' ' && shown.text.ends_with(' ') && was.last() == Some(&None)) {
            shown.text.push(*c);
            shown.boxes.push(boxes[i]);
            was.push(Some(i));
            shown.starts.push(true);
        }
    }
    Placed { shown, was }
}

/// Which of `words` each letter is a part of: the one it stands on.
fn under(codes: &[char], boxes: &[Area], words: &Words) -> Vec<Option<usize>> {
    let mut out = vec![None; codes.len()];
    let Words { all: words, whole } = words;
    if words.is_empty() {
        return out;
    }
    let mut spans: Vec<(Area, usize)> = words
        .iter()
        .enumerate()
        .filter_map(|(i, w)| Some((w.syllables.iter().map(|s| s.1).reduce(join)?, i)))
        .collect();
    spans.sort_by(|a, b| a.0[1].total_cmp(&b.0[1]));
    let tallest = spans.iter().map(|(a, _)| a[3] - a[1]).fold(0.0, f64::max);
    for (i, [x0, y0, x1, y1]) in boxes.iter().enumerate() {
        if codes[i].is_whitespace() || (x1 <= x0 && y1 <= y0) {
            continue;
        }
        let (x, y) = (f64::midpoint(*x0, *x1), f64::midpoint(*y0, *y1));
        // A sign without a width stands on the edge. Where the file tells the text of a few words at once, poppler spreads
        // it evenly over them and the gaps between.
        let near = if *whole && indic(codes[i]) && codes[i].is_alphabetic() | sign(codes[i]) { 0.3 } else { 0.06 };
        let slack = |a: &Area| near * (a[2] - a[0]).min(a[3] - a[1]);
        let from = spans.partition_point(|(a, _)| a[1] < y - 1.1 * tallest);
        let to = spans.partition_point(|(a, _)| a[1] <= y + 0.1 * tallest);
        let off = |a: &Area| (a[0] - x).max(x - a[2]).max(a[1] - y).max(y - a[3]).max(0.0);
        out[i] = spans[from..to]
            .iter()
            .filter(|(a, _)| off(a) <= slack(a))
            .min_by(|(a, i), (b, k)| off(a).total_cmp(&off(b)).then(i.cmp(k)))
            .map(|(_, i)| *i);
    }
    out
}

#[cfg(test)]
mod tests {
    use super::*;
    use andromeda_pdf::indic::Word;

    fn word(syllables: &[(&str, f64, f64)]) -> Word {
        Word { upright: false, apart: false, syllables: syllables.iter().map(|(t, x0, x1)| ((*t).to_owned(), [*x0, 1.0, *x1, 11.0])).collect() }
    }

    fn words(all: Vec<Word>) -> Words {
        Words { all, whole: false }
    }

    fn line(text: &str) -> (Vec<char>, Vec<Area>) {
        let boxes = (0_u32..).zip(text.chars()).map(|(i, _)| [f64::from(i) * 5.0, 0.0, f64::from(i) * 5.0 + 5.0, 12.0]).collect();
        (text.chars().collect(), boxes)
    }

    #[test]
    fn a_word_takes_the_place_of_what_the_file_says() {
        // As Word stores it: the sign before a letter by that letter's name.
        let (codes, boxes) = line("a ममल ाइ bc");
        let read = place(&codes, &boxes, &words(vec![word(&[("मि", 10.0, 20.0), ("ला", 20.0, 35.0), ("इ", 35.0, 40.0)])]));
        assert_eq!(read.shown.text, "a मिलाइ bc");
        assert_eq!(read.shown.starts, [true, true, true, false, true, false, true, true, true, true]);
        assert_eq!(read.shown.boxes[2..4], [[10.0, 0.0, 20.0, 12.0]; 2]);
        assert_eq!(read.was, [Some(0), Some(1), None, None, None, None, None, Some(8), Some(9), Some(10)]);
    }

    #[test]
    fn words_that_are_not_on_the_page_are_left_out() {
        let (codes, boxes) = line("क ख");
        let far = Word { upright: false, apart: false, syllables: vec![("ग".to_owned(), [0.0, 50.0, 5.0, 60.0])] };
        assert_eq!(place(&codes, &boxes, &words(vec![far])).shown.text, "क ख");
        // The same word drawn twice, to look bold.
        let twice = words(vec![word(&[("क", 0.0, 5.0)]), word(&[("क", 0.1, 5.1)])]);
        assert_eq!(place(&codes, &boxes, &twice).shown.text, "क ख");
    }

    #[test]
    fn narrow_spaces_inside_words_go() {
        // As poppler gives a line of 9 pt: the letters end to end, the spaces with the gap they stand for.
        let read = |line: &[(&str, f64)]| {
            let (mut codes, mut boxes, mut x) = (Vec::new(), Vec::new(), 50.0);
            for (text, space) in line {
                for c in text.chars() {
                    boxes.push([x, 100.0, x + 6.0, 118.7]);
                    codes.push(c);
                    x += 6.0;
                }
                boxes.push([x, 100.0, x + space, 118.7]);
                codes.push(' ');
                x += space;
            }
            place(&codes, &boxes, &Words::default()).shown.text
        };
        assert_eq!(read(&[("भाडा", 2.5), ("हरे", 1.0), ("क", 2.6), ("कु", 0.5), ("रा", 2.6), ("क्", 0.5), ("ता", 3.0)]).trim_end(), "भाडा हरेक कुरा क्ता");
        // Nothing changes in other scripts, nor beside them.
        assert_eq!(read(&[("re", 1.0), ("ad", 3.0), ("के", 1.0), ("ok", 3.0)]).trim_end(), "re ad के ok");
    }
}
