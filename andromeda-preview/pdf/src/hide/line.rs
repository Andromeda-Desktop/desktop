//! A line that loses words is set again. An empty place as long as the word tells which word it was: of a list of
//! 73,000 words about one in a hundred fits. So the letters left are put at their font's own distances, with boxes of
//! one width among them, and nothing on the page is measured by what is gone.

use super::follow::{Fate, Glyph, Shift};
use std::collections::HashMap;

/// Letters that stand on one line, close enough to be read as one.
#[derive(Clone, Debug)]
pub(super) struct Line {
    /// Along it, and up from it; a unit long.
    pub along: (f64, f64),
    pub up: (f64, f64),
    /// Its baseline, along `up`.
    pub base: f64,
    pub size: f64,
    /// Its letters in the order they are read, by their number on the page.
    pub all: Vec<usize>,
    pub from: f64,
    pub to: f64,
}

#[derive(Clone, Copy, Debug, PartialEq)]
enum Side {
    Left,
    Right,
    Middle,
    Both,
}

/// What a line is made of now.
#[derive(Clone, Debug)]
enum Part {
    /// Letters of a word: the number of each and how far it stands from the start, and how long it is.
    Word(Vec<(usize, f64)>, f64),
    /// The spaces between two words, and how wide it is.
    Gap(Vec<usize>, f64),
    /// What is hidden: where it began and ended.
    Box(f64, f64),
}

/// A line to set, with its place.
#[derive(Clone, Debug)]
pub(super) struct Setting {
    line: Line,
    parts: Vec<Part>,
    side: Side,
    /// The room it has.
    room: (f64, f64),
    /// All of it goes, and it was as long as those round it.
    whole: bool,
    /// The colour behind and the lines under its words go with them.
    gone: Vec<usize>,
}

/// A box over what is hidden, in the space of the page: its corners.
pub(super) type Quad = [(f64, f64); 4];

fn dot(a: (f64, f64), b: (f64, f64)) -> f64 {
    a.0 * b.0 + a.1 * b.1
}

/// To a fiftieth of the size: finer distances follow from how the program that made the file rounded those before them.
fn rough(v: f64, size: f64) -> f64 {
    let step = size / 50.0;
    (v / step).round() * step
}

fn long(g: &Glyph) -> f64 {
    g.wide * g.at[0].hypot(g.at[1])
}

fn high(g: &Glyph) -> f64 {
    g.at[2].hypot(g.at[3]) * g.tall.abs()
}

/// Below the letters and above them, in ems.
pub(super) const BAND: (f64, f64) = (-0.25, 0.87);

pub(super) fn quad(line: &Line, from: f64, to: f64) -> Quad {
    let (low, top) = (line.base + BAND.0 * line.size, line.base + BAND.1 * line.size);
    [(from, low), (to, low), (to, top), (from, top)].map(|(a, b)| (line.along.0 * a + line.up.0 * b, line.along.1 * a + line.up.1 * b))
}

/// Dots that lead from words to a number at the end of the line, as their places in it.
pub(super) fn leader(line: &Line, says: &dyn Fn(usize) -> char) -> Option<std::ops::Range<usize>> {
    let mut best = 0..0;
    let (mut from, mut dots) = (0, 0);
    for (n, &i) in line.all.iter().enumerate() {
        match says(i) {
            '.' | '\u{b7}' | '\u{2026}' | '_' => dots += 1,
            ' ' => {}
            _ => (from, dots) = (n + 1, 0),
        }
        if dots > 5 && n + 1 - from > best.len() {
            best = from..n + 1;
        }
    }
    (!best.is_empty()).then_some(best)
}

/// The part of a line from one letter to before another.
pub(super) fn part(line: &Line, letters: std::ops::Range<usize>, glyphs: &[Glyph]) -> Option<Line> {
    let all = line.all.get(letters).filter(|all| !all.is_empty())?.to_vec();
    let place = |i: usize| dot(line.along, (glyphs[i].at[4], glyphs[i].at[5]));
    let from = place(all[0]);
    let to = all.iter().map(|&i| place(i) + long(&glyphs[i])).fold(from, f64::max);
    Some(Line { all, from, to, ..line.clone() })
}

/// Letters with their places along the line and up from it.
type Row = Vec<(usize, f64, f64)>;

/// The lines of a page, those of one direction in the order they are read.
pub(super) fn lines(glyphs: &[Glyph]) -> Vec<Line> {
    // By direction, to a degree.
    let mut ways: HashMap<i32, Vec<usize>> = HashMap::new();
    for (i, g) in glyphs.iter().enumerate() {
        if g.ink && !g.down && high(g) > 0.1 && g.at.iter().all(|v| v.is_finite()) && g.at[0].hypot(g.at[1]) > 1e-6 {
            #[allow(clippy::cast_possible_truncation)]
            ways.entry(g.at[1].atan2(g.at[0]).to_degrees().round() as i32 % 360).or_default().push(i);
        }
    }
    let mut out = Vec::new();
    for all in ways.into_values() {
        let first = &glyphs[all[0]];
        let n = first.at[0].hypot(first.at[1]);
        let along = (first.at[0] / n, first.at[1] / n);
        let mut up = (-along.1, along.0);
        if dot(up, (first.at[2], first.at[3])) * first.tall < 0.0 {
            up = (along.1, -along.0);
        }
        let place = |i: usize| {
            let g = &glyphs[i];
            (dot(along, (g.at[4], g.at[5])), dot(up, (g.at[4], g.at[5])))
        };
        let mut sorted: Vec<(usize, f64, f64)> = all.iter().map(|&i| (i, place(i).0, place(i).1)).collect();
        sorted.sort_by(|a, b| b.2.total_cmp(&a.2));
        // Those on one height, small raised ones with the rest.
        let mut rows: Vec<(f64, f64, Row)> = Vec::new();
        for one in sorted {
            let size = high(&glyphs[one.0]);
            let near = rows.iter_mut().rev().take(6).find(|(base, most, _)| {
                // Small ones beside one much larger are lines of their own.
                let like = if size.max(*most) < 1.8 * size.min(*most) { size.max(*most) } else { size.min(*most) };
                (*base - one.2).abs() < 0.42 * like
            });
            if let Some((base, most, row)) = near {
                if size > *most * 1.05 {
                    (*base, *most) = (one.2, size);
                }
                row.push(one);
            } else {
                rows.push((one.2, size, vec![one]));
            }
        }
        for (_, _, mut row) in rows {
            // A sign that goes back a little stands before what follows it.
            let begins = |one: &(usize, f64, f64)| {
                let g = &glyphs[one.0];
                let sign = if long(g).abs() < 0.05 * high(g) { 0.08 * high(g) } else { 0.0 };
                ((one.1 + long(g).min(0.0) - sign) * 50.0).round()
            };
            row.sort_by(|a, b| begins(a).total_cmp(&begins(b)).then(a.0.cmp(&b.0)));
            let mut now: Option<Line> = None;
            let mut before = 0.0;
            for (i, a, b) in row {
                let g = &glyphs[i];
                let (end, size) = (a + long(g), high(g));
                // The large first letter of a chapter is no part of the line that starts beside it.
                let like = size.max(before) < 1.8 * size.min(before);
                let beside = size.max(before);
                before = size;
                if let Some(line) = &mut now
                    && like
                    && a - line.to < 1.3 * beside
                {
                    line.to = line.to.max(end);
                    if size > line.size * 1.05 {
                        (line.size, line.base) = (size, b);
                    }
                    line.all.push(i);
                    continue;
                }
                out.extend(now.take());
                now = Some(Line { along, up, base: b, size, all: vec![i], from: a, to: end });
            }
            out.extend(now);
        }
    }
    out.sort_by(|a, b| b.base.total_cmp(&a.base).then(a.from.total_cmp(&b.from)));
    out
}

fn middle(mut all: Vec<f64>) -> Option<f64> {
    if all.is_empty() {
        return None;
    }
    let at = all.len() / 2;
    Some(*all.select_nth_unstable_by(at, f64::total_cmp).1)
}

/// Each letter of a line with the distance to the end of the one before it.
fn distances(line: &Line, glyphs: &[Glyph]) -> Vec<(usize, f64)> {
    let mut end = line.from;
    line.all
        .iter()
        .map(|&i| {
            let g = &glyphs[i];
            let a = dot(line.along, (g.at[4], g.at[5]));
            let by = a - end;
            end = end.max(a + long(g));
            (i, by)
        })
        .collect()
}

/// What the lines nothing is taken from tell: how far their words stand apart.
pub(super) fn usual_gap(lines: &[&Line], glyphs: &[Glyph], blank: &dyn Fn(usize) -> bool) -> f64 {
    let mut gaps = Vec::new();
    for line in lines {
        let mut wide = 0.0;
        let mut spaces = false;
        for (i, by) in distances(line, glyphs) {
            if blank(i) {
                wide += by + long(&glyphs[i]);
                spaces = true;
            } else {
                if spaces || by > 0.18 * line.size {
                    gaps.push((wide + by) / line.size);
                }
                (wide, spaces) = (0.0, false);
            }
        }
    }
    middle(gaps).map_or(0.26, |g| ((g * 50.0).round() / 50.0).clamp(0.18, 0.4))
}

/// A straight edge of something drawn, from one point of the page to another.
pub(super) type Edge = [(f64, f64); 2];

/// What a page has around a line.
pub(super) struct Around<'a> {
    pub lines: &'a [Line],
    /// The fields of a form.
    pub boxes: &'a [[f64; 4]],
    pub edges: &'a [Edge],
    pub sheet: [f64; 4],
}

/// From the least to the most of what the corners of a rectangle are along a direction.
fn along(r: [f64; 4], v: (f64, f64)) -> (f64, f64) {
    let all = [(r[0], r[1]), (r[2], r[1]), (r[0], r[3]), (r[2], r[3])].map(|p| dot(p, v));
    (all.iter().copied().fold(f64::MAX, f64::min), all.iter().copied().fold(f64::MIN, f64::max))
}

/// How a line that loses letters is to be set. How long it was says how long the hidden words were: its room is told by
/// what else is on the page.
pub(super) fn plan(
    index: usize, around: &Around, glyphs: &[Glyph], hit: &dyn Fn(usize) -> bool, blank: &dyn Fn(usize) -> bool, gap: f64,
) -> Setting {
    let others = around.lines;
    let line = others[index].clone();
    let size = line.size;
    let parts = parts(&line, glyphs, hit, blank);
    let gone = line.all.iter().copied().filter(|&i| hit(i)).collect();
    // What stands above and below it tells how it was laid out.
    let mut near: Vec<&Line> = others
        .iter()
        .enumerate()
        .filter(|(i, o)| {
            *i != index
                && dot(o.along, line.along) > 0.999
                && (o.base - line.base).abs() > 0.5 * size
                && (o.base - line.base).abs() < 14.0 * size
                && o.from < line.to
                && line.from < o.to
        })
        .map(|(_, o)| o)
        .collect();
    near.sort_by(|a, b| (a.base - line.base).abs().total_cmp(&(b.base - line.base).abs()));
    near.truncate(8);
    let same = |a: f64, b: f64| (a - b).abs() < 0.12 * size;
    let left = near.iter().filter(|o| same(o.from, line.from)).count();
    let right: Vec<&&Line> = near.iter().filter(|o| same(o.to, line.to)).collect();
    let centre = |o: &Line| (o.from + o.to) / 2.0;
    let between = near.iter().filter(|o| same(centre(o), centre(&line)) && !same(o.from, line.from)).count();
    // Nothing need stand near a line in the middle of the page, or at its right edge.
    let all = || others.iter().filter(|o| dot(o.along, line.along) > 0.999);
    let (begin, finish) = (all().map(|o| o.from).fold(line.from, f64::min), all().map(|o| o.to).fold(line.to, f64::max));
    let alone = left == 0 && right.is_empty() && between == 0 && line.from - begin > 1.5 * size;
    let mid_page = alone && (centre(&line) - f64::midpoint(begin, finish)).abs() < 0.3 * size;
    let edge_page = alone && same(line.to, finish);
    // Two lines that end with it and begin with each other are a column, whatever this one begins with.
    let column = right.iter().any(|o| right.iter().any(|p| !std::ptr::eq(**o, **p) && same(o.from, p.from)) || (o.from - line.from).abs() < 4.0 * size);
    let side = if !right.is_empty() && (left > 0 || column) {
        Side::Both
    } else if edge_page || (!right.is_empty() && left == 0) {
        Side::Right
    } else if mid_page || (left == 0 && between > 0) {
        Side::Middle
    } else {
        Side::Left
    };
    // Never into what stands beside it on the same line.
    let beside = others.iter().enumerate().filter(|(i, o)| *i != index && dot(o.along, line.along) > 0.999 && (o.base - line.base).abs() < 0.6 * size);
    let mut room = (f64::MIN, f64::MAX);
    for (_, o) in beside {
        if o.from >= line.to - 0.01 {
            room.1 = room.1.min(o.from - 0.5 * size);
        } else if o.to <= line.from + 0.01 {
            room.0 = room.0.max(o.to + 0.5 * size);
        }
    }
    // Nor into a field, which stays where it is.
    for b in around.boxes {
        let ((from, to), (low, high)) = (along(*b, line.along), along(*b, line.up));
        if low < line.base + 0.6 * size && high > line.base {
            if from > line.to - 0.4 * size {
                room.1 = room.1.min((from - 0.2 * size).max(line.to));
            } else if to < line.from + 0.4 * size {
                room.0 = room.0.max((to + 0.2 * size).min(line.from));
            }
        }
    }
    // Nor over the lines of a table; what is close round the words is a mark on them, and goes with them.
    for [a, b] in around.edges {
        let (x, y) = ((dot(*a, line.along), dot(*b, line.along)), (dot(*a, line.up), dot(*b, line.up)));
        let level = line.base + 0.3 * size;
        if (x.0 - x.1).abs() > 0.1 * size || y.0.min(y.1) > level || y.0.max(y.1) < level {
            continue;
        }
        if x.0 > line.to + 0.25 * size {
            room.1 = room.1.min(x.0 - 0.25 * size);
        } else if x.0 < line.from - 0.25 * size {
            room.0 = room.0.max(x.0 + 0.25 * size);
        }
    }
    // Between the edges that the other lines have, or as far from one side of the sheet as they are from the other.
    let quiet = |o: &&Line| !o.all.iter().any(|&i| hit(i));
    let (first, last) = all().filter(quiet).fold((f64::MAX, f64::MIN), |(a, b), o| (a.min(o.from), b.max(o.to)));
    let sheet = along(around.sheet, line.along);
    let mut finish = last.max(sheet.1 - (first.min(line.from) - sheet.0));
    if line.to > finish + 0.12 * size {
        finish = sheet.1 - size;
    }
    let mut begin = first.min(sheet.0 + (sheet.1 - last.max(line.to)));
    if line.from < begin - 0.12 * size {
        begin = sheet.0 + size;
    }
    // Lines that begin with it and end about where each other do are a column.
    let ends: Vec<f64> = near.iter().copied().filter(quiet).filter(|o| same(o.from, line.from)).map(|o| o.to).collect();
    let edge = ends.iter().copied().fold(f64::MIN, f64::max);
    let least: f64 = parts.iter().map(|p| match p {
        Part::Word(_, wide) | Part::Gap(_, wide) => *wide,
        Part::Box(..) => 2.2 * size,
    }).sum();
    if ends.iter().filter(|e| edge - **e < 4.0 * size).count() > 1 && least * 0.95 < edge - line.from {
        finish = edge;
    }
    room = match side {
        Side::Left => (line.from, finish.min(room.1)),
        Side::Right => (begin.max(room.0), line.to),
        Side::Middle => {
            let mid = near.iter().find(|o| same(centre(o), centre(&line))).map_or_else(|| centre(&line), |o| centre(o));
            let half = (mid - begin.max(room.0)).min(finish.min(room.1) - mid);
            (mid - half, mid + half)
        }
        Side::Both => (line.from, line.to),
    };
    if room.1 - room.0 < size {
        room = (line.from, line.to);
    }
    let whole = matches!(parts.as_slice(), [Part::Box(..)]) && near.iter().any(|o| o.to - o.from > 12.0 * size && line.to - line.from > 0.8 * (o.to - o.from));
    let mut out = Setting { line, parts, side, room, whole, gone };
    if side == Side::Both {
        for part in &mut out.parts {
            if let Part::Gap(_, wide) = part {
                *wide = gap * size;
            }
        }
    }
    out
}

fn parts(line: &Line, glyphs: &[Glyph], hit: &dyn Fn(usize) -> bool, blank: &dyn Fn(usize) -> bool) -> Vec<Part> {
    let size = line.size;
    let all = distances(line, glyphs);
    // What the whole line was drawn wider or narrower by.
    let spread = middle(all.iter().skip(1).filter(|(i, by)| !blank(*i) && by.abs() < 0.18 * size).map(|(_, by)| *by).collect()).unwrap_or(0.0);
    let spread = if spread.abs() < 0.012 * size { 0.0 } else { spread };
    let steady = rough(spread, size);
    let mut out: Vec<Part> = Vec::new();
    let mut spaces: Vec<usize> = Vec::new();
    let mut open = 0.0;
    let mut end = line.from;
    for (n, (i, by)) in all.into_iter().enumerate() {
        let (from, to) = (end + by, end + by + long(&glyphs[i]));
        end = end.max(to);
        if blank(i) {
            open += by + long(&glyphs[i]);
            spaces.push(i);
            continue;
        }
        if n > 0 && (!spaces.is_empty() || by > 0.18 * size) {
            out.push(Part::Gap(std::mem::take(&mut spaces), rough((open + by).max(0.0), size)));
        }
        open = 0.0;
        if hit(i) {
            // What is hidden side by side is hidden as one.
            let before = match out.as_slice() {
                [.., Part::Box(..)] => 1,
                [.., Part::Box(..), Part::Gap(..)] => 2,
                _ => 0,
            };
            if before == 2 {
                out.pop();
            }
            match out.last_mut() {
                Some(Part::Box(_, last)) if before > 0 => *last = to.max(*last),
                _ => out.push(Part::Box(from, to)),
            }
            continue;
        }
        // Some programs draw a letter again and again, a little beside it, to make it bold: those stay together.
        if let Some(Part::Word(word, wide)) = out.last_mut()
            && let Some((other, at)) = word.iter().rev().take(80).find(|(o, _)| glyphs[*o].code == glyphs[i].code && glyphs[*o].font == glyphs[i].font)
            && let old = dot(line.along, (glyphs[*other].at[4], glyphs[*other].at[5]))
            && (from - old).abs() < 0.12 * size
        {
            let at = at + from - old;
            *wide = wide.max(at + long(&glyphs[i]));
            word.push((i, at));
            continue;
        }
        let by = if (by - spread).abs() < 0.18 * size { rough(by - spread, size) + steady } else { rough(by, size) };
        match out.last_mut() {
            Some(Part::Word(word, wide)) => {
                word.push((i, *wide + by));
                *wide = wide.max(*wide + by + long(&glyphs[i]));
            }
            _ => out.push(Part::Word(vec![(i, 0.0)], long(&glyphs[i]))),
        }
    }
    if let (Some(Part::Word(..) | Part::Box(..)), false) = (out.last(), spaces.is_empty()) {
        out.push(Part::Gap(spaces, 0.0));
    }
    // A line starts with something that is seen.
    if matches!(out.first(), Some(Part::Gap(..))) {
        out.remove(0);
    }
    out
}

impl Setting {
    pub const fn size(&self) -> f64 {
        self.line.size
    }

    fn sums(&self) -> (f64, f64, usize, usize) {
        let (mut words, mut gaps, mut spaces, mut boxes) = (0.0, 0.0, 0, 0);
        for part in &self.parts {
            match part {
                Part::Word(_, long) => words += long,
                Part::Gap(_, wide) => {
                    gaps += wide;
                    spaces += usize::from(*wide > 0.0);
                }
                Part::Box(..) => boxes += 1,
            }
        }
        (words, gaps, spaces, boxes)
    }

    /// How narrow its letters get with boxes this wide: 1 when they keep their width.
    pub fn narrow(&self, wide: f64) -> f64 {
        let (words, gaps, _, boxes) = self.sums();
        let room = self.room.1 - self.room.0;
        #[allow(clippy::cast_precision_loss)]
        let left = room - boxes as f64 * wide;
        if words <= 0.0 { if left >= -0.01 { 1.0 } else { (room / wide).max(0.05) } } else { (left / (words + gaps * 0.75)).clamp(0.05, 1.0) }
    }

    /// Sets it with boxes this wide: where each letter goes, what lay along it, and the boxes.
    #[allow(clippy::cast_precision_loss)]
    pub fn set(&self, glyphs: &[Glyph], wide: f64, fates: &mut [Fate]) -> (Shift, Vec<Quad>) {
        let (words, gaps, spaces, boxes) = self.sums();
        let room = self.room.1 - self.room.0;
        let mut wide = if self.whole { room } else { wide.min(room.max(self.line.size * 0.5)) };
        let mut narrow = 1.0;
        let mut open = 1.0;
        let took = |narrow: f64, open: f64, wide: f64| (words + gaps * open) * narrow + boxes as f64 * wide;
        if words > 0.0 {
            if took(1.0, 1.0, wide) > room {
                open = ((room - boxes as f64 * wide - words) / gaps.max(1e-6)).clamp(0.75, 1.0);
                if took(1.0, open, wide) > room {
                    narrow = (room - boxes as f64 * wide) / (words + gaps * open);
                    if narrow < 0.7 {
                        narrow = 0.7;
                        wide = ((room - took(narrow, open, 0.0)) / boxes as f64).max(self.line.size * 0.5);
                    }
                }
            } else if self.side == Side::Both && spaces > 0 {
                let most = (room - words - boxes as f64 * wide) / gaps.max(1e-6);
                // A line that lost much is not pulled apart to its old length.
                if most < 2.2 {
                    open = most;
                }
            }
        }
        let all = took(narrow, open, wide);
        let mut at = match self.side {
            Side::Left | Side::Both => self.room.0,
            Side::Right => self.room.1 - all,
            Side::Middle => f64::midpoint(self.room.0, self.room.1) - all / 2.0,
        };
        for &i in &self.gone {
            fates[i] = Fate::Gone;
        }
        let along = self.line.along;
        let mut stops: Vec<(f64, f64)> = Vec::new();
        let mut quads = Vec::new();
        let put = |i: usize, to: f64, fates: &mut [Fate]| {
            let g = &glyphs[i];
            let by = to - dot(along, (g.at[4], g.at[5]));
            fates[i] = Fate::Move { by: (along.0 * by, along.1 * by), narrow };
        };
        for part in &self.parts {
            match part {
                Part::Word(word, wide) => {
                    for &(i, by) in word {
                        let new = at + by * narrow;
                        put(i, new, fates);
                        let old = dot(along, (glyphs[i].at[4], glyphs[i].at[5]));
                        stops.push((old, new));
                        stops.push((old + long(&glyphs[i]), new + long(&glyphs[i]) * narrow));
                    }
                    at += wide * narrow;
                }
                Part::Gap(all, wide) => {
                    for &i in all {
                        if fates[i] != Fate::Gone {
                            put(i, at, fates);
                        }
                    }
                    at += wide * open * narrow;
                }
                Part::Box(from, to) => {
                    stops.push((*from, at));
                    quads.push(quad(&self.line, at, at + wide));
                    at += wide;
                    stops.push((*to, at));
                }
            }
        }
        // Spaces between two hidden words, and before the first: nothing says how many there were.
        for &i in &self.line.all {
            if fates[i] == Fate::Stay {
                fates[i] = Fate::Gone;
            }
        }
        stops.sort_by(|a, b| a.0.total_cmp(&b.0));
        for i in 1..stops.len() {
            stops[i].1 = stops[i].1.max(stops[i - 1].1);
        }
        let size = self.line.size;
        let band = (self.line.base + BAND.0 * size, self.line.base + BAND.1 * size);
        (Shift { along, up: self.line.up, band, stops }, quads)
    }
}
