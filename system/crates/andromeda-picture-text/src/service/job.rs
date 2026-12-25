//! One picture being read: which of its lines is read next, by which reader, and what each line is in the end.

use crate::geom::{Quad, bounds};
use crate::proto::{Reader, Reading};
use crate::rule::{ACCENTS, KEPT, PROBE, accents, again};
use crate::script::{self, Script, Seen};
use std::collections::BTreeSet;

/// A Chinese line read this surely is Chinese, not another script's strokes.
const SURE_CHINESE: f32 = 0.8;

enum Line {
    Unread,
    /// Waits for the reader that takes it again; holds what the fast one read.
    Again(Reader, Reading),
    /// With a reader now; holds what the fast one read, once it has.
    Busy(Option<Reading>),
    /// Read by the fast one; what becomes of it depends on the picture's accents and scripts, not all known yet.
    /// `latin`: the model of the other script it looked like has found none of it.
    Held {
        fast: Reading,
        latin: bool,
    },
    Done,
}

pub struct Job {
    /// The scripts whose models may read.
    ready: Vec<Script>,
    /// The scripts whose models are on this computer.
    here: Vec<Script>,
    lines: Vec<(Quad, Line)>,
    found: bool,
    focus: Option<[f32; 4]>,
    fast: usize,
    accents: usize,
    seen: Seen,
    missing: BTreeSet<&'static str>,
    sure_chinese: bool,
}

fn overlaps(a: [f32; 4], b: [f32; 4]) -> bool {
    a[0] < b[2] && b[0] < a[2] && a[1] < b[3] && b[1] < a[3]
}

/// A line as it is told: nothing where it was read too badly.
fn kept(reading: Reading) -> Reading {
    if reading.confidence >= KEPT && !reading.text.is_empty() {
        return reading;
    }
    Reading { confidence: reading.confidence, ..Reading::default() }
}

impl Job {
    pub fn new(ready: Vec<Script>, here: Vec<Script>) -> Self {
        Self {
            ready,
            here,
            lines: Vec::new(),
            found: false,
            focus: None,
            fast: 0,
            accents: 0,
            seen: Seen::default(),
            missing: BTreeSet::new(),
            sure_chinese: false,
        }
    }

    /// Reads what touches this box of the picture first.
    pub fn focus(&mut self, focus: [f32; 4]) {
        self.focus = Some(focus);
    }

    /// The lines detection found, in reading order.
    pub fn found(&mut self, lines: impl IntoIterator<Item = Quad>) {
        if !self.found {
            self.found = true;
            self.lines = lines.into_iter().map(|quad| (quad, Line::Unread)).collect();
        }
    }

    /// The next line to read and its reader, which count as running from here on.
    pub fn next(&mut self) -> Option<(u32, Reader)> {
        let waits = |line: &Line| matches!(line, Line::Unread | Line::Again(..));
        let outside = |quad: &Quad| !self.focus.is_some_and(|focus| overlaps(bounds(quad), focus));
        let (number, (_, line)) = self
            .lines
            .iter_mut()
            .enumerate()
            .filter(|(_, (_, line))| waits(line))
            .min_by_key(|(number, (quad, _))| (outside(quad), *number))?;
        let (reader, fast) = match std::mem::replace(line, Line::Done) {
            Line::Again(reader, fast) => (reader, Some(fast)),
            _ => (Reader::Fast, None),
        };
        *line = Line::Busy(fast);
        Some((number as u32, reader))
    }

    /// What a reader made of a line. Returns the lines this settles, each with its final reading.
    pub fn read(&mut self, number: u32, reader: Reader, reading: Reading) -> Vec<(u32, Reading)> {
        let mut settled = Vec::new();
        let Some((_, line)) = self.lines.get_mut(number as usize) else { return settled };
        let Line::Busy(fast) = line else { return settled };
        match (reader, fast.take()) {
            (Reader::Fast, _) => self.first(number, reading, &mut settled),
            (Reader::Accurate, fast) => {
                *line = Line::Done;
                let better = fast.filter(|_| reading.text.is_empty()).unwrap_or(reading);
                settled.push((number, kept(better)));
            }
            (Reader::Script(script), Some(fast)) => {
                if reading.text.chars().any(|c| script.owns(c)) {
                    *line = Line::Done;
                    settled.push((number, kept(reading)));
                } else {
                    // Not that script after all.
                    self.accents += accents(&fast.text);
                    *line = Line::Held { fast, latin: true };
                }
            }
            (Reader::Script(_), None) => {}
        }
        self.release(&mut settled);
        settled
    }

    /// The fast reader's line: another script's goes to its model or is left empty, a Latin one is held.
    fn first(&mut self, number: u32, reading: Reading, settled: &mut Vec<(u32, Reading)>) {
        self.fast += 1;
        let script = script::guess(&reading.text, reading.confidence, reading.headline, self.seen);
        match script {
            Script::Devanagari => self.seen.devanagari += 1,
            Script::Cyrillic => self.seen.cyrillic += 1,
            Script::ChineseJapanese => self.sure_chinese |= reading.confidence >= SURE_CHINESE,
            Script::Latin => {}
        }
        if script == Script::Latin {
            self.accents += accents(&reading.text);
            self.lines[number as usize].1 = Line::Held { fast: reading, latin: false };
        } else {
            self.elsewhere(number, script, reading, settled);
        }
    }

    /// Another script's line goes to its model, or is left empty without one.
    fn elsewhere(&mut self, number: u32, script: Script, fast: Reading, settled: &mut Vec<(u32, Reading)>) {
        let line = &mut self.lines[number as usize].1;
        if self.ready.contains(&script) {
            *line = Line::Again(Reader::Script(script), fast);
        } else {
            if !self.here.contains(&script) {
                self.missing.insert(script.name());
            }
            *line = Line::Done;
            settled.push((number, Reading::default()));
        }
    }

    /// Once enough lines are read to know the picture's accents, each held line is final, goes to the accurate
    /// reader, or turns out to be of a script the picture has shown since it was read.
    fn release(&mut self, settled: &mut Vec<(u32, Reading)>) {
        if self.fast < PROBE.min(self.lines.len()) {
            return;
        }
        let accented = self.accents >= ACCENTS;
        for index in 0..self.lines.len() {
            if !matches!(self.lines[index].1, Line::Held { .. }) {
                continue;
            }
            let Line::Held { fast, latin } = std::mem::replace(&mut self.lines[index].1, Line::Done) else { continue };
            let number = index as u32;
            let script = if latin {
                Script::Latin
            } else {
                script::guess(&fast.text, fast.confidence, fast.headline, self.seen)
            };
            if script != Script::Latin {
                self.elsewhere(number, script, fast, settled);
            } else if again(fast.confidence, &fast.text, accented) {
                self.lines[index].1 = Line::Again(Reader::Accurate, fast);
            } else {
                settled.push((number, kept(fast)));
            }
        }
    }

    /// Whether every line found is final.
    pub fn done(&self) -> bool {
        self.found && self.lines.iter().all(|(_, line)| matches!(line, Line::Done))
    }

    /// The models that are not on this computer and whose scripts the picture seems to have.
    pub fn missing(&self) -> Vec<&'static str> {
        let mut missing = self.missing.clone();
        // The fast reader makes unsure Chinese characters of Devanagari too.
        if self.seen.devanagari > 0 && !self.sure_chinese {
            missing.remove(Script::ChineseJapanese.name());
        }
        missing.into_iter().collect()
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn quad(row: usize) -> Quad {
        let y = row as f32 * 30.0;
        [[0.0, y], [100.0, y], [100.0, y + 20.0], [0.0, y + 20.0]]
    }

    fn job(lines: usize, ready: &[Script], here: &[Script]) -> Job {
        let mut job = Job::new(ready.to_vec(), here.to_vec());
        job.found((0..lines).map(quad));
        job
    }

    fn reading(text: &str, confidence: f32) -> Reading {
        Reading { text: text.into(), confidence, headline: 0.0, words: Vec::new() }
    }

    fn texts(settled: &[(u32, Reading)]) -> Vec<(u32, &str)> {
        settled.iter().map(|(line, r)| (*line, r.text.as_str())).collect()
    }

    #[test]
    fn lines_in_the_focus_come_first_and_the_last_focus_counts() {
        let mut job = job(6, &[], &[]);
        job.focus([0.0, 0.0, 200.0, 10.0]);
        job.focus([0.0, 95.0, 200.0, 140.0]);
        let order: Vec<u32> = std::iter::from_fn(|| job.next()).map(|(line, _)| line).collect();
        assert_eq!(order, [3, 4, 0, 1, 2, 5]);
    }

    #[test]
    fn sure_latin_lines_are_told_once_and_the_others_read_again() {
        let mut job = job(3, &[], &[]);
        for _ in 0..3 {
            job.next().unwrap();
        }
        // Held until all three are read, few as they are.
        assert!(job.read(0, Reader::Fast, reading("Open", 0.99)).is_empty());
        assert!(job.read(1, Reader::Fast, reading("Price 4.50", 0.99)).is_empty());
        let settled = job.read(2, Reader::Fast, reading("Sdve", 0.6));
        assert_eq!(texts(&settled), [(0, "Open")]);
        assert_eq!(job.next(), Some((1, Reader::Accurate)));
        assert_eq!(job.next(), Some((2, Reader::Accurate)));
        assert_eq!(job.next(), None);
        assert!(!job.done());
        // An empty second reading leaves the first one.
        assert_eq!(texts(&job.read(1, Reader::Accurate, reading("", 0.0))), [(1, "Price 4.50")]);
        assert_eq!(texts(&job.read(2, Reader::Accurate, reading("Save", 0.98))), [(2, "Save")]);
        assert!(job.done() && job.missing().is_empty());
    }

    #[test]
    fn an_accented_picture_is_read_by_the_accurate_reader_and_what_is_too_unsure_is_left_out() {
        let mut job = job(PROBE + 2, &[], &[]);
        while job.next().is_some() {}
        let mut settled = Vec::new();
        settled.extend(job.read(0, Reader::Fast, reading("Zażółć", 0.99)));
        for line in 1..PROBE as u32 {
            settled.extend(job.read(line, Reader::Fast, reading("plain", 0.99)));
        }
        assert!(settled.is_empty(), "{settled:?}");
        assert_eq!(job.next(), Some((0, Reader::Accurate)));
        assert_eq!(texts(&job.read(0, Reader::Accurate, reading("Zażółć", 0.4))), [(0, "")]);
    }

    #[test]
    fn another_scripts_line_goes_to_its_model_or_is_reported_missing_and_never_told_as_latin() {
        let cyrillic = reading("3akpbITb OKHO", 0.9);
        let mut without = job(1, &[], &[]);
        without.next().unwrap();
        assert_eq!(texts(&without.read(0, Reader::Fast, cyrillic.clone())), [(0, "")]);
        assert_eq!(without.missing(), ["cyrillic"]);
        assert!(without.done());

        // There, but not asked for: nothing is missing.
        let mut unasked = job(1, &[], &[Script::Cyrillic]);
        unasked.next().unwrap();
        assert_eq!(texts(&unasked.read(0, Reader::Fast, cyrillic.clone())), [(0, "")]);
        assert!(unasked.missing().is_empty());

        let mut with = job(2, &[Script::Cyrillic], &[Script::Cyrillic]);
        with.next().unwrap();
        with.next().unwrap();
        assert!(with.read(0, Reader::Fast, cyrillic.clone()).is_empty());
        assert!(with.read(1, Reader::Fast, cyrillic.clone()).is_empty());
        assert_eq!(with.next(), Some((0, Reader::Script(Script::Cyrillic))));
        assert_eq!(with.next(), Some((1, Reader::Script(Script::Cyrillic))));
        assert_eq!(
            texts(&with.read(0, Reader::Script(Script::Cyrillic), reading("Закрыть окно", 0.99))),
            [(0, "Закрыть окно")]
        );
        // That model finds no Cyrillic: the line is Latin after all, and read again as any unsure one.
        assert!(with.read(1, Reader::Script(Script::Cyrillic), reading("3akpbITb", 0.9)).is_empty());
        assert_eq!(with.next(), Some((1, Reader::Accurate)));
    }

    #[test]
    fn a_line_read_before_the_picture_showed_its_script_still_reaches_its_model() {
        let mut job = job(3, &[Script::Devanagari], &[Script::Devanagari]);
        while job.next().is_some() {}
        // Too weak a sign on its own: no headline was made out.
        assert!(job.read(0, Reader::Fast, reading("}", 0.4)).is_empty());
        let stroked = Reading { headline: 0.9, ..reading("gHt", 0.4) };
        assert!(job.read(1, Reader::Fast, stroked.clone()).is_empty());
        assert!(job.read(2, Reader::Fast, stroked).is_empty());
        let next: Vec<_> = std::iter::from_fn(|| job.next()).collect();
        let devanagari = Reader::Script(Script::Devanagari);
        assert_eq!(next, [(0, devanagari), (1, devanagari), (2, devanagari)]);
    }

    #[test]
    fn chinese_made_of_devanagari_is_not_reported_missing() {
        let mut job = job(2, &[], &[]);
        job.next().unwrap();
        job.next().unwrap();
        job.read(0, Reader::Fast, reading("艰球", 0.4));
        job.read(1, Reader::Fast, Reading { headline: 0.9, ..reading("gHt", 0.4) });
        assert_eq!(job.missing(), ["devanagari"]);
    }
}
