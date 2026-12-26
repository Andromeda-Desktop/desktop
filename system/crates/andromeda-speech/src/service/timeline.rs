//! Where reading is: the sound made and not yet heard, and the sentence and word that begin at places in it.
//! Positions are bytes of 16-bit sound handed to the player since it last started over.

use std::ops::Range;

#[derive(Clone, Debug, PartialEq, Eq)]
pub enum Mark {
    Sentence(usize),
    /// A word of a sentence, by its bytes in that sentence.
    Word(usize, Range<usize>),
}

pub struct Timeline {
    sound: Vec<u8>,
    /// The position of the first byte of `sound`.
    base: u64,
    written: u64,
    /// Where the running player began: nothing before it can be waiting in it.
    floor: u64,
    lag: u64,
    marks: std::collections::VecDeque<(u64, Mark)>,
    /// The sentence that is heard and where it began.
    heard: usize,
    heard_at: u64,
}

impl Timeline {
    /// `lag` is what a player holds before it is heard.
    pub fn new(lag: u64) -> Self {
        Self { sound: Vec::new(), base: 0, written: 0, floor: 0, lag, marks: [].into(), heard: 0, heard_at: 0 }
    }

    fn produced(&self) -> u64 {
        self.base + self.sound.len() as u64
    }

    fn played(&self) -> u64 {
        self.written.saturating_sub(self.lag).max(self.floor)
    }

    /// Bytes made and not yet written.
    pub fn waiting(&self) -> u64 {
        self.produced() - self.written
    }

    pub fn heard(&self) -> usize {
        self.heard
    }

    /// The bytes of the heard sentence that were heard.
    pub fn within_sentence(&self) -> u64 {
        self.played().saturating_sub(self.heard_at)
    }

    /// Appends `samples`, with each mark at its sample in them.
    pub fn add(&mut self, samples: &[i16], marks: impl IntoIterator<Item = (usize, Mark)>) {
        let start = self.produced();
        self.marks.extend(marks.into_iter().map(|(at, mark)| (start + 2 * at as u64, mark)));
        self.sound.extend(samples.iter().flat_map(|s| s.to_le_bytes()));
    }

    /// Up to `most` bytes to write next.
    pub fn next(&self, most: usize) -> &[u8] {
        let from = (self.written - self.base) as usize;
        &self.sound[from..self.sound.len().min(from + most)]
    }

    /// `bytes` more were written; answers with the marks that are now heard.
    pub fn advance(&mut self, bytes: usize) -> Vec<Mark> {
        self.written += bytes as u64;
        let played = self.played();
        let mut reached = Vec::new();
        while self.marks.front().is_some_and(|&(at, _)| at <= played) {
            let Some((at, mark)) = self.marks.pop_front() else { break };
            if let Mark::Sentence(sentence) = mark {
                (self.heard, self.heard_at) = (sentence, at);
            }
            reached.push(mark);
        }
        // What was heard is not written again. Freed in steps, so the rest is not moved at every write.
        let done = (played - self.base) as usize;
        if done > 1 << 16 {
            self.sound.drain(..done);
            self.base = played;
        }
        reached
    }

    /// The player was cut off: what it had not played is written again.
    pub fn rewind(&mut self) {
        let played = self.played() & !1;
        (self.written, self.floor) = (played, played);
    }

    /// Everything is dropped and `sentence` is the next to be made and heard.
    pub fn restart(&mut self, sentence: usize) {
        *self = Self { heard: sentence, ..Self::new(self.lag) };
    }

    /// The marks that were not reached, once all sound was heard.
    pub fn rest(&mut self) -> Vec<Mark> {
        self.marks.drain(..).map(|(_, mark)| mark).collect()
    }
}

/// The sentence a skip of `by` goes to from `from`. One back from the middle of a sentence is its start.
pub fn skip_target(from: usize, by: i32, in_the_middle: bool) -> usize {
    let by = if by < 0 && in_the_middle { by + 1 } else { by };
    from.saturating_add_signed(by as isize)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn marks_are_reached_when_their_sound_is_heard_not_when_it_is_written() {
        let mut line = Timeline::new(100);
        line.add(&[0; 100], [(0, Mark::Sentence(0)), (0, Mark::Word(0, 0..3)), (60, Mark::Word(0, 4..7))]);
        assert_eq!(line.advance(20), [Mark::Sentence(0), Mark::Word(0, 0..3)]);
        assert_eq!(line.advance(180), []);
        line.add(&[0; 100], [(0, Mark::Sentence(1))]);
        assert_eq!(line.advance(20), [Mark::Word(0, 4..7)]);
        assert_eq!(line.advance(80), [Mark::Sentence(1)]);
        assert_eq!((line.heard(), line.within_sentence()), (1, 0));
    }

    #[test]
    fn a_pause_writes_again_what_was_not_heard() {
        let mut line = Timeline::new(100);
        line.add(&[0; 200], [(100, Mark::Word(0, 4..7))]);
        line.advance(250);
        assert_eq!(line.waiting(), 150);
        line.rewind();
        assert_eq!(line.waiting(), 250);
        // The new player has nothing yet: the word is heard only after its own lag.
        assert_eq!(line.advance(140), []);
        assert_eq!(line.advance(10), [Mark::Word(0, 4..7)]);
        // A second pause right away goes back no further than the first.
        line.rewind();
        line.rewind();
        assert_eq!(line.waiting(), 200);
    }

    #[test]
    fn one_sentence_back_from_the_middle_is_the_start_of_this_one() {
        assert_eq!(skip_target(3, -1, true), 3);
        assert_eq!(skip_target(3, -1, false), 2);
        assert_eq!(skip_target(3, -2, true), 2);
        assert_eq!(skip_target(3, 2, true), 5);
        assert_eq!(skip_target(1, -5, false), 0);
    }
}
