//! A language without a recorded voice: `espeak-ng` says it itself, as a machine. A sentence is made at once, since that
//! takes a few milliseconds, and handed out in pieces.

use super::espeak::Espeak;
use crate::proto::{Reply, Word};
use crate::text;
use anyhow::Result;
use std::ops::Range;

/// Words a minute at the normal speed.
const PACE: f32 = 165.0;
/// Pieces a second.
const PIECES: u32 = 4;

struct Sentence {
    text: String,
    rate: f32,
    samples: Vec<i16>,
    /// Each word's bytes and the sample it begins at.
    words: Vec<(Range<usize>, usize)>,
    /// The next sample and word to hand out.
    at: usize,
    word: usize,
}

pub struct Voice {
    espeak: Espeak,
    sentence: Option<Sentence>,
}

/// The words of `text`, each with the sample of the first sound in it. `heard`: characters of the text with their
/// samples. A word that has none begins with the one after it.
fn placed(text: &str, heard: &[(usize, usize)], samples: usize) -> Vec<(Range<usize>, usize)> {
    let bytes: Vec<usize> = text.char_indices().map(|(at, _)| at).collect();
    let heard: Vec<(usize, usize)> =
        heard.iter().filter_map(|&(character, sample)| Some((*bytes.get(character)?, sample.min(samples)))).collect();
    let mut out: Vec<(Range<usize>, usize)> = Vec::new();
    let mut next = samples;
    for word in text::words(text).into_iter().rev() {
        let first = heard.iter().find(|(at, _)| word.contains(at)).map_or(next, |&(_, sample)| sample.min(next));
        next = first;
        out.push((word, first));
    }
    out.reverse();
    out
}

impl Voice {
    pub fn new(espeak: Espeak) -> Self {
        Self { espeak, sentence: None }
    }

    fn make(&mut self, text: String, rate: f32) -> Result<Sentence> {
        let sound = self.espeak.say(&text, (PACE * rate).round() as u32)?;
        let words = placed(&text, &sound.words, sound.samples.len());
        Ok(Sentence { text, rate, samples: sound.samples, words, at: 0, word: 0 })
    }

    pub fn say(&mut self, text: String, rate: f32) -> Result<Reply> {
        self.sentence = Some(self.make(text, rate)?);
        self.next(rate)
    }

    /// The next piece of the sentence. At a new speed it goes on with the word that comes next.
    pub fn next(&mut self, rate: f32) -> Result<Reply> {
        let Some(mut sentence) = self.sentence.take() else {
            return Ok(Reply::Chunk { last: true, words: Vec::new(), samples: Vec::new() });
        };
        if rate.to_bits() != sentence.rate.to_bits() {
            let word = sentence.word;
            let share = sentence.at as f32 / sentence.samples.len().max(1) as f32;
            sentence = self.make(sentence.text, rate)?;
            sentence.word = word;
            let before = word.checked_sub(1).and_then(|w| sentence.words.get(w)).map_or(0, |w| w.1);
            let after = sentence.words.get(word).map_or(sentence.samples.len(), |w| w.1);
            sentence.at = ((share * sentence.samples.len() as f32) as usize).clamp(before, after);
        }
        let start = sentence.at;
        let end = (start + (self.espeak.rate / PIECES) as usize).min(sentence.samples.len());
        let last = end == sentence.samples.len();
        let mut words = Vec::new();
        while let Some((range, sample)) = sentence.words.get(sentence.word).filter(|w| w.1 < end || last) {
            words.push(Word {
                start: range.start as u32,
                end: range.end as u32,
                at: (sample.saturating_sub(start)).min(end - start) as u32,
            });
            sentence.word += 1;
        }
        let samples = sentence.samples[start..end].to_vec();
        sentence.at = end;
        if !last {
            self.sentence = Some(sentence);
        }
        Ok(Reply::Chunk { last, words, samples })
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_word_begins_with_its_first_sound() {
        let text = "यो 25.5% हो, \u{2014} Asha";
        let found = placed(text, &[(0, 0), (3, 40), (6, 50), (9, 90), (15, 130)], 200);
        let found: Vec<_> = found.into_iter().map(|(range, at)| (&text[range], at)).collect();
        assert_eq!(found, [("यो", 0), ("25.5%", 40), ("हो", 90), ("Asha", 130)]);
    }

    #[test]
    fn a_word_without_a_sound_of_its_own_begins_with_the_next() {
        assert_eq!(placed("a b c", &[(0, 0), (4, 70), (99, 80)], 100), [(0..1, 0), (2..3, 70), (4..5, 70)]);
    }
}
