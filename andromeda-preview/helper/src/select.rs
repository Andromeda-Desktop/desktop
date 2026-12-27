//! Which letters a drag over a page takes: from the letter nearest to where it began to the letter nearest to where it
//! is, in reading order. Poppler's own selection jumps to other lines once the pointer is past the end of one.

use andromeda_pdf::spell::{Like, likes};

/// A box in points from the top left: x0, y0, x1, y1.
pub type Area = [f64; 4];

/// The letters of a page in reading order, each with its box, and the lines they stand in.
pub struct Letters {
    text: Vec<char>,
    boxes: Vec<Area>,
    /// Where one ends in the middle of a syllable no caret stands; empty when they are all letters of their own.
    starts: Vec<bool>,
    lines: Vec<Line>,
    /// The lines of each block: one below the other in one column, about one size.
    blocks: Vec<(Area, std::ops::Range<usize>)>,
}

struct Line {
    area: Area,
    letters: std::ops::Range<usize>,
    /// Its letters stand one below the other, as in text turned a quarter.
    upright: bool,
}

#[derive(Clone, Copy, PartialEq, Eq)]
pub enum Unit {
    Letter,
    Word,
    Line,
}

pub(crate) fn join(a: Area, b: Area) -> Area {
    [a[0].min(b[0]), a[1].min(b[1]), a[2].max(b[2]), a[3].max(b[3])]
}

fn drawn(b: &Area) -> bool {
    b[2] > b[0] && b[3] > b[1]
}

/// How far `v` is outside `from..to`.
fn outside(v: f64, from: f64, to: f64) -> f64 {
    (from - v).max(v - to).max(0.0)
}

fn right_to_left(c: char) -> bool {
    matches!(u32::from(c), 0x0590..=0x08ff | 0xfb1d..=0xfdff | 0xfe70..=0xfeff | 0x10800..=0x10fff | 0x1e800..=0x1efff)
}

impl Letters {
    /// `boxes` has one box for each character of `text`.
    #[must_use]
    pub fn new(text: &str, boxes: Vec<Area>) -> Option<Self> {
        let text: Vec<char> = text.chars().collect();
        if text.len() != boxes.len() {
            return None;
        }
        let mut lines = Vec::new();
        let mut from = 0;
        for i in 0..=text.len() {
            if i < text.len() && text[i] != '\n' && !apart(&text, &boxes, from, i) {
                continue;
            }
            lines.extend(line(&text, &boxes, from..i));
            from = if i < text.len() && text[i] == '\n' { i + 1 } else { i };
        }
        let mut blocks: Vec<(Area, std::ops::Range<usize>)> = Vec::new();
        for (i, line) in lines.iter().enumerate() {
            if let Some((area, held)) = blocks.last_mut() {
                let (above, here) = (lines[i - 1].area, line.area);
                let (tall, now) = (above[3] - above[1], here[3] - here[1]);
                if !line.upright && !lines[i - 1].upright && here[0] < above[2] && above[0] < here[2]
                    && here[1] - above[3] < 0.8 * tall.min(now) && here[1] > above[1] && now < 1.35 * tall && tall < 1.35 * now
                {
                    *area = join(*area, here);
                    held.end = i + 1;
                    continue;
                }
            }
            blocks.push((line.area, i..i + 1));
        }
        Some(Self { text, boxes, starts: Vec::new(), lines, blocks })
    }

    /// The letters of each line, in reading order. Cells of a table far apart are lines of their own.
    pub fn rows(&self) -> impl Iterator<Item = std::ops::Range<usize>> {
        self.lines.iter().map(|l| l.letters.clone())
    }

    /// `starts` says of each letter whether it can be parted from the one before it.
    #[must_use]
    pub fn joined(mut self, starts: Vec<bool>) -> Self {
        if starts.len() == self.text.len() {
            self.starts = starts;
        }
        self
    }

    /// The places of `query`, a box for each line of each: capitals, accents and the kind of digits don't count, and a
    /// new line is a space.
    #[must_use]
    pub fn find(&self, query: &str) -> Vec<Area> {
        self.places(query, false).into_iter().flat_map(|letters| self.areas(letters)).collect()
    }

    #[must_use]
    pub fn chars(&self) -> &[char] {
        &self.text
    }

    #[must_use]
    pub fn area(&self, letter: usize) -> Area {
        self.boxes[letter]
    }

    /// Which letters say `query`, compared as [`Letters::find`] does; with `whole` not as a part of another word, but for
    /// the endings that Nepali and Hindi write onto a name, and also as "asha.rai" in an address.
    #[must_use]
    pub fn places(&self, query: &str, whole: bool) -> Vec<std::ops::Range<usize>> {
        let mut said: Vec<(char, usize)> = Vec::with_capacity(self.text.len());
        let part = |c: char| if whole && matches!(c, '.' | '_' | '-') { ' ' } else { c };
        for (i, &c) in self.text.iter().enumerate() {
            for c in alike(part(c)) {
                if c != ' ' || said.last().is_some_and(|(last, _)| *last != ' ') {
                    said.push((c, i));
                }
            }
        }
        let mut wanted: Vec<char> = query.trim().chars().map(part).flat_map(alike).collect();
        wanted.dedup_by(|a, b| *a == ' ' && *b == ' ');
        let mut out = Vec::new();
        let mut at = 0;
        while !wanted.is_empty() && at + wanted.len() <= said.len() {
            if said[at..].iter().zip(&wanted).all(|((c, _), want)| c == want) {
                let (first, last) = (said[at].1, said[at + wanted.len() - 1].1);
                let goes_on = |i: usize| self.text[i].is_alphanumeric() && self.text[i + 1].is_alphanumeric() && self.close(i);
                let starts = first == 0 || !goes_on(first - 1);
                let ends = !wanted[wanted.len() - 1].is_ascii_alphanumeric() || last + 1 == self.text.len() || !goes_on(last);
                if whole && !(starts && ends) {
                    at += 1;
                    continue;
                }
                out.push(first..last + 1);
                at += wanted.len();
            } else {
                at += 1;
            }
        }
        out
    }

    /// Which letters are likely another spelling of `query`, and whether that is sure: the same name in the other script.
    #[must_use]
    pub fn likes(&self, query: &str) -> Vec<Like> {
        likes(&self.text, query, &|i| i + 1 < self.text.len() && !self.close(i))
    }

    /// The next letter stands right beside this one: cells of a table follow each other without a space.
    fn close(&self, i: usize) -> bool {
        let (a, b) = (&self.boxes[i], &self.boxes[i + 1]);
        let tall = (a[3] - a[1]).max(b[3] - b[1]);
        !drawn(a) || !drawn(b) || (outside(b[0], a[0], a[2]).min(outside(a[0], b[0], b[2])) < 0.3 * tall && outside(b[1], a[1], a[3]).min(outside(a[1], b[1], b[3])) < 0.3 * tall)
    }

    /// The box of the letters themselves, for each line that has some of them.
    #[must_use]
    pub fn tight(&self, letters: std::ops::Range<usize>) -> Vec<Area> {
        let part = |line: &Line| line.letters.start.max(letters.start)..line.letters.end.min(letters.end);
        let ink = |i: &usize| drawn(&self.boxes[*i]) && !self.text[*i].is_whitespace();
        self.lines.iter().filter_map(|l| part(l).filter(ink).map(|i| self.boxes[i]).reduce(join)).collect()
    }

    /// The line a point means: one of the block it is in, else one beside it, else the nearest.
    fn line_at(&self, x: f64, y: f64) -> Option<usize> {
        let (_, held) = self.blocks.iter().min_by(|(a, _), (b, _)| {
            let far = |r: &Area| {
                let (beside, above) = (outside(x, r[0], r[2]), outside(y, r[1], r[3]));
                // Beside the text of a line is that line, however far.
                if above > 0.0 { above + 0.05 * beside } else { 0.001 * beside }
            };
            far(a).total_cmp(&far(b))
        })?;
        held.clone().min_by(|&a, &b| {
            let far = |i: usize| {
                let r = &self.lines[i].area;
                (y - f64::midpoint(r[1], r[3])).abs() + 0.001 * outside(x, r[0], r[2])
            };
            far(a).total_cmp(&far(b))
        })
    }

    /// Between which letters a point is: the number of letters before it, never inside a syllable.
    fn caret(&self, x: f64, y: f64) -> usize {
        let at = self.beside(x, y);
        // The letters of a syllable share a box, so that past its first one is past them all.
        (at..self.text.len()).find(|&i| self.starts.get(i).is_none_or(|start| *start)).unwrap_or(self.text.len())
    }

    fn beside(&self, x: f64, y: f64) -> usize {
        // Over or under all there is: from its start, to its end.
        if self.lines.iter().all(|l| y < l.area[1]) {
            return 0;
        }
        if self.lines.iter().all(|l| y > l.area[3]) {
            return self.text.len();
        }
        let Some(line) = self.line_at(x, y).map(|i| &self.lines[i]) else {
            return 0;
        };
        let axis = usize::from(line.upright);
        let at = if line.upright { y } else { x };
        let nearest = line.letters.clone().filter(|&i| drawn(&self.boxes[i])).min_by(|&a, &b| {
            let far = |i: usize| outside(at, self.boxes[i][axis], self.boxes[i][axis + 2]);
            far(a).total_cmp(&far(b))
        });
        let Some(i) = nearest else {
            return line.letters.start;
        };
        let past = at > f64::midpoint(self.boxes[i][axis], self.boxes[i][axis + 2]);
        // Upwards text and right to left text run against the axis.
        let back = right_to_left(self.text[i]) || (line.upright && self.runs_up(line));
        if past == back { i } else { i + 1 }
    }

    fn runs_up(&self, line: &Line) -> bool {
        let mut seen = line.letters.clone().filter(|&i| drawn(&self.boxes[i]));
        let (first, last) = (seen.next(), seen.next_back());
        first.zip(last).is_some_and(|(a, b)| self.boxes[a][1] > self.boxes[b][1])
    }

    /// The letters from one point to another, whole words or lines when asked.
    #[must_use]
    pub fn between(&self, from: (f64, f64), to: (f64, f64), unit: Unit) -> std::ops::Range<usize> {
        let (a, b) = (self.caret(from.0, from.1), self.caret(to.0, to.1));
        let (mut a, mut b) = (a.min(b), a.max(b));
        match unit {
            Unit::Letter => {}
            Unit::Word => {
                if a == b {
                    // The letter under the pointer, whichever half of it that was.
                    let on = |i: usize| i < self.text.len() && !self.text[i].is_whitespace();
                    if on(a) && self.holds(a, to) {
                        b += 1;
                    } else if a > 0 && on(a - 1) && self.holds(a - 1, to) {
                        a -= 1;
                    } else {
                        return a..a;
                    }
                }
                while a > 0 && self.same_word(a - 1, a) {
                    a -= 1;
                }
                while b > 0 && b < self.text.len() && self.same_word(b - 1, b) {
                    b += 1;
                }
            }
            Unit::Line => {
                let line = |at: (f64, f64)| self.line_at(at.0, at.1).map(|i| self.lines[i].letters.clone());
                for held in [line(from), line(to)].into_iter().flatten() {
                    a = a.min(held.start);
                    b = b.max(held.end);
                }
            }
        }
        a..b
    }

    fn holds(&self, i: usize, at: (f64, f64)) -> bool {
        const REACH: f64 = 2.0;
        let b = &self.boxes[i];
        outside(at.0, b[0], b[2]) <= REACH && outside(at.1, b[1], b[3]) <= REACH
    }

    fn same_word(&self, i: usize, next: usize) -> bool {
        // The signs that join a word: "don't", "well-known", a number with a point in it.
        let inner = |c: char| matches!(c, '\'' | '’' | '-' | '\u{ad}' | '\u{200c}' | '\u{200d}' | '.' | ',' | '_' | '@');
        // Vowel signs of Devanagari and the like are no letters of their own, but no marks to stop at either.
        let letter = |c: char| c.is_alphanumeric() || (u32::from(c) > 0x2ff && !c.is_whitespace() && !stop(c));
        let (a, b) = (self.text[i], self.text[next]);
        if letter(a) && letter(b) {
            return true;
        }
        let whole = |k: Option<usize>| k.and_then(|k| self.text.get(k)).is_some_and(|&c| letter(c));
        (letter(a) && inner(b) && whole(next.checked_add(1))) || (inner(a) && letter(b) && whole(i.checked_sub(1)))
    }

    #[must_use]
    pub fn text(&self, letters: std::ops::Range<usize>) -> String {
        self.text[letters].iter().collect()
    }

    /// The box of each line, or part of one, that `letters` has something of.
    #[must_use]
    pub fn areas(&self, letters: std::ops::Range<usize>) -> Vec<Area> {
        let mut out: Vec<Area> = Vec::new();
        for line in &self.lines {
            let part = line.letters.start.max(letters.start)..line.letters.end.min(letters.end);
            let ink = |i: &usize| drawn(&self.boxes[*i]) && !self.text[*i].is_whitespace();
            if part.start < part.end && let Some(area) = part.filter(ink).map(|i| self.boxes[i]).reduce(join) {
                // As tall as the line, so that a part of it and the whole look the same.
                out.push(if line.upright { [line.area[0], area[1], line.area[2], area[3]] } else { [area[0], line.area[1], area[2], line.area[3]] });
            }
        }
        // The boxes of close lines overlap, and marked twice the strip between them is darker: they meet halfway.
        for i in 1..out.len() {
            let ([ax0, ay0, ax1, ay1], [bx0, by0, bx1, by1]) = (out[i - 1], out[i]);
            if ax0 < bx1 && bx0 < ax1 && ay0 < by0 && by0 < ay1 && ay1 < by1 {
                let meet = f64::midpoint(ay1, by0);
                out[i - 1][3] = meet;
                out[i][1] = meet;
            }
        }
        out
    }
}

/// What `c` is compared as in a search: nothing for a sign that only joins or parts letters.
fn alike(c: char) -> Vec<char> {
    use glib::{DecompositionKind, Unichar};
    match c {
        '\u{200b}'..='\u{200d}' | '\u{ad}' | '\u{feff}' => Vec::new(),
        c if c.is_whitespace() => vec![' '],
        '०'..='९' => char::from_digit(u32::from(c) - u32::from('०'), 10).into_iter().collect(),
        'ँ' => vec!['ं'],
        '\u{900}'..='\u{97f}' => c.fully_decompose(DecompositionKind::Canonical),
        c => c.fully_decompose(DecompositionKind::Canonical).into_iter().filter(|part| !('\u{300}'..='\u{36f}').contains(part)).flat_map(|part| part.to_lowercase()).collect(),
    }
}

/// Punctuation past Latin that ends a word: the danda, CJK stops and brackets, quotes and dashes.
fn stop(c: char) -> bool {
    matches!(u32::from(c), 0x0964 | 0x0965 | 0x060c | 0x061b | 0x061f | 0x06d4 | 0x2000..=0x200b | 0x200e..=0x206f | 0x3000..=0x303f | 0xff00..=0xff0f | 0xff1a..=0xff20)
}

/// The letter `i` stands far from the one before it in what began at `from`: another cell or column.
fn apart(text: &[char], boxes: &[Area], from: usize, i: usize) -> bool {
    let Some(before) = (from..i).rev().find(|&k| drawn(&boxes[k]) && !text[k].is_whitespace()) else {
        return false;
    };
    if text[i].is_whitespace() || !drawn(&boxes[i]) {
        return false;
    }
    let (a, b) = (&boxes[before], &boxes[i]);
    let tall = (a[3] - a[1]).max(b[3] - b[1]);
    a[1] < b[3] && b[1] < a[3] && outside(b[0], a[0], a[2]).min(outside(a[0], b[0], b[2])) > 2.5 * tall
}

fn line(text: &[char], boxes: &[Area], letters: std::ops::Range<usize>) -> Option<Line> {
    let ink: Vec<usize> = letters.clone().filter(|&i| drawn(&boxes[i]) && !text[i].is_whitespace()).collect();
    let area = ink.iter().map(|&i| boxes[i]).reduce(join)?;
    let middle = |i: usize, axis: usize| f64::midpoint(boxes[i][axis], boxes[i][axis + 2]);
    let (first, last) = (ink[0], ink[ink.len() - 1]);
    let upright = ink.len() > 2 && (middle(last, 1) - middle(first, 1)).abs() > 2.0 * (middle(last, 0) - middle(first, 0)).abs();
    Some(Line { area, letters, upright })
}

#[cfg(test)]
mod tests {
    use super::*;

    /// Lines of text, each letter 5 wide and as tall as asked, at a place.
    fn page(lines: &[(&str, f64, f64, f64)]) -> Letters {
        let mut text = String::new();
        let mut boxes = Vec::new();
        for (i, &(words, x, y, tall)) in lines.iter().enumerate() {
            if i > 0 {
                text.push('\n');
                boxes.push([0.0; 4]);
            }
            for (k, c) in words.chars().enumerate() {
                text.push(c);
                let x = x + 5.0 * k as f64;
                boxes.push([x, y, x + 5.0, y + tall]);
            }
        }
        Letters::new(&text, boxes).unwrap()
    }

    fn drag(p: &Letters, from: (f64, f64), to: (f64, f64), unit: Unit) -> String {
        p.text(p.between(from, to, unit))
    }

    #[test]
    fn past_the_end_of_a_line_is_still_that_line() {
        let p = page(&[("Hill Walking Club", 50.0, 50.0, 30.0), ("Members", 50.0, 82.0, 12.0), ("First", 50.0, 120.0, 10.0), ("Last", 250.0, 120.0, 10.0)]);
        for x in [90.0, 120.0, 260.0, 500.0] {
            assert_eq!(drag(&p, (48.0, 88.0), (x, 90.0), Unit::Letter), "Members");
        }
        assert_eq!(drag(&p, (300.0, 60.0), (50.0, 66.0), Unit::Letter), "Hill Walking Club"); // backwards
    }

    #[test]
    fn two_columns_are_read_one_after_the_other() {
        let p = page(&[("left one", 50.0, 50.0, 10.0), ("left two", 50.0, 62.0, 10.0), ("right one", 150.0, 55.0, 10.0), ("right two", 150.0, 67.0, 10.0)]);
        // Between two lines of the right column, close to its left edge: not the left column.
        assert_eq!(drag(&p, (150.0, 60.0), (152.0, 66.4), Unit::Line), "right one\nright two");
        assert_eq!(drag(&p, (50.0, 55.0), (105.0, 68.0), Unit::Letter), "left one\nleft two");
    }

    #[test]
    fn a_word_is_taken_whole_and_without_what_follows_it() {
        let p = page(&[("Go: don't stop, at 3.50.", 0.0, 0.0, 10.0), ("काठमाडौं, नेपाल।", 0.0, 40.0, 10.0)]);
        let word = |x: f64, y: f64| drag(&p, (x, y), (x, y), Unit::Word);
        assert_eq!(word(1.0, 5.0), "Go");
        assert_eq!(word(31.0, 5.0), "don't");
        assert_eq!(word(58.0, 5.0), "stop");
        assert_eq!(word(103.0, 5.0), "3.50");
        assert_eq!(word(12.0, 45.0), "काठमाडौं");
        assert_eq!(word(62.0, 45.0), "नेपाल");
        assert_eq!(word(300.0, 5.0), "");
    }

    #[test]
    fn right_to_left_letters_count_from_the_right() {
        let mut p = page(&[("سلام", 0.0, 0.0, 10.0)]);
        p.boxes.reverse();
        assert_eq!(drag(&p, (25.0, 5.0), (10.0, 5.0), Unit::Letter), "سل");
    }

    #[test]
    fn cells_far_apart_get_a_box_each() {
        let p = page(&[("First          Last", 0.0, 0.0, 10.0)]);
        assert_eq!(p.areas(0..p.text.len()), [[0.0, 0.0, 25.0, 10.0], [75.0, 0.0, 95.0, 10.0]]);
    }

    #[test]
    fn words_are_found_across_lines_and_with_other_digits() {
        let p = page(&[("Résumé of the", 0.0, 0.0, 10.0), ("year २०८३", 0.0, 12.0, 10.0)]);
        assert_eq!(p.find("resume"), [[0.0, 0.0, 30.0, 10.0]]);
        assert_eq!(p.find("The  year").len(), 2);
        assert_eq!(p.find("2083"), [[25.0, 12.0, 45.0, 22.0]]);
        assert!(p.find("month").is_empty());
        let p = page(&[("Rain, Asha Rai's: asha.rai@x.np", 0.0, 0.0, 10.0), ("आशा राईले", 0.0, 12.0, 10.0)]);
        assert_eq!(p.places("Rai", true), [11..14, 23..26]);
        assert_eq!(p.places("asha rai", true), [6..14, 18..26]);
        assert_eq!(p.places("आशा राई", true).len(), 1);
        assert_eq!(p.places("Rai", false).len(), 3);
        let p = page(&[("", 0.0, 0.0, 10.0)]);
        assert!(p.find(" ").is_empty());
    }

    #[test]
    fn a_syllable_is_taken_whole() {
        let mut p = page(&[("किताब", 0.0, 0.0, 10.0)]);
        p.boxes = vec![[0.0, 0.0, 10.0, 10.0], [0.0, 0.0, 10.0, 10.0], [10.0, 0.0, 20.0, 10.0], [10.0, 0.0, 20.0, 10.0], [20.0, 0.0, 25.0, 10.0]];
        let p = p.joined(vec![true, false, true, false, true]);
        assert_eq!(drag(&p, (1.0, 5.0), (8.0, 5.0), Unit::Letter), "कि");
        assert_eq!(drag(&p, (1.0, 5.0), (17.0, 5.0), Unit::Letter), "किता");
        assert_eq!(drag(&p, (15.0, 5.0), (15.0, 5.0), Unit::Word), "किताब");
    }

    #[test]
    fn the_whole_page_is_all_of_it() {
        let p = page(&[("a b", 100.0, 100.0, 10.0), ("c", 100.0, 200.0, 10.0)]);
        assert_eq!(drag(&p, (0.0, 0.0), (600.0, 800.0), Unit::Letter), "a b\nc");
        assert_eq!(drag(&page(&[("", 0.0, 0.0, 10.0)]), (0.0, 0.0), (600.0, 800.0), Unit::Letter), "");
    }
}
