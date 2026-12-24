//! Turns the text a model adds into `Heard` signals. A word is final once the next one begins or after a second of
//! sound without one; until then it is the running end.

use crate::service::audio::CAPTURE_RATE;
use std::time::{Duration, Instant};

/// Sound without new text after which the last word is taken as said.
const QUIET: usize = CAPTURE_RATE as usize;

#[derive(Default)]
pub struct Transcript {
    /// Final text not yet told.
    finals: String,
    /// The word that may still grow.
    tail: String,
    /// The running end the caller has.
    shown: String,
    /// Whether anything final was told: the first of it starts without a space.
    told: bool,
    quiet: usize,
}

impl Transcript {
    /// Takes what `samples` of sound added, which may be nothing.
    pub fn hear(&mut self, text: &str, samples: usize) {
        if text.is_empty() {
            self.quiet += samples;
            if self.quiet >= QUIET {
                self.finish();
            }
            return;
        }
        self.quiet = 0;
        self.tail.push_str(text);
        if let Some(word) = self.tail.rfind(' ') {
            self.finals.extend(self.tail.drain(..word));
        }
    }

    /// Takes the running end as final.
    pub fn finish(&mut self) {
        self.finals.push_str(&self.tail);
        self.tail.clear();
    }

    fn spaced<'a>(&self, text: &'a str) -> &'a str {
        if self.told { text } else { text.trim_start() }
    }

    /// The next `Heard` to tell: its text and whether it is final.
    pub fn next(&mut self) -> Option<(String, bool)> {
        let finals = self.spaced(&self.finals).to_owned();
        if !finals.is_empty() {
            self.finals.clear();
            self.shown.clear();
            self.told = true;
            return Some((finals, true));
        }
        let tail = self.spaced(&self.tail);
        if tail == self.shown {
            return None;
        }
        self.shown = tail.to_owned();
        Some((self.shown.clone(), false))
    }
}

/// One signal in a tenth of a second.
#[derive(Default)]
pub struct Limit(Option<Instant>);

impl Limit {
    const GAP: Duration = Duration::from_millis(100);

    pub fn open(&self, now: Instant) -> bool {
        self.0.is_none_or(|last| now.duration_since(last) >= Self::GAP)
    }

    pub fn used(&mut self, now: Instant) {
        self.0 = Some(now);
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn told(transcript: &mut Transcript) -> Vec<(String, bool)> {
        std::iter::from_fn(|| transcript.next()).collect()
    }

    fn heard(text: &str, fin: bool) -> (String, bool) {
        (text.to_owned(), fin)
    }

    #[test]
    fn a_word_is_final_when_the_next_begins_and_the_finals_join_up() {
        let mut transcript = Transcript::default();
        transcript.hear(" hel", 1000);
        assert_eq!(told(&mut transcript), [heard("hel", false)]);
        transcript.hear("lo wor", 1000);
        assert_eq!(told(&mut transcript), [heard("hello", true), heard(" wor", false)]);
        transcript.hear("ld", 1000);
        assert_eq!(told(&mut transcript), [heard(" world", false)]);
        // Silence shorter than a second changes nothing.
        transcript.hear("", QUIET - 1);
        assert_eq!(told(&mut transcript), []);
        transcript.hear("", 1);
        assert_eq!(told(&mut transcript), [heard(" world", true)]);
        transcript.hear(" again", 1000);
        assert_eq!(told(&mut transcript), [heard(" again", false)]);
    }

    #[test]
    fn a_signal_waits_a_tenth_of_a_second_after_the_one_before() {
        let start = Instant::now();
        let mut limit = Limit::default();
        assert!(limit.open(start));
        limit.used(start);
        assert!(!limit.open(start + Duration::from_millis(99)));
        assert!(limit.open(start + Duration::from_millis(100)));
    }
}
