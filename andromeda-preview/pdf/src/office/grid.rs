//! The tables of a document as sheets of cells: those that go on over pages as one, a row to each row of the page, the
//! title above and the notes below.

use crate::edit::layout::Align;
use crate::office::page::{Area, Look, Para, Piece, Sheet, nepali};
use crate::office::table::{Cell, Edge, Table, Turn, strips};
use crate::office::{Read, heads};

/// What a cell holds, and how it looks.
#[derive(Clone, Debug, Default)]
pub struct Item {
    pub text: String,
    /// Signs of notes, raised behind it.
    pub marks: String,
    /// The parts of its words, by how they look.
    pub runs: Vec<(String, Look)>,
    pub look: Look,
    pub align: Option<Align>,
    pub fill: Option<u32>,
    pub edges: [Edge; 4],
    pub turn: Turn,
    pub column: usize,
    pub across: usize,
    pub down: usize,
    /// How many lines it has there.
    pub lines: usize,
    /// How far it stands in from the column's edge, in points.
    pub inset: f64,
    /// Where it is: which of the pages read, and the part of it.
    pub page: usize,
    pub area: Area,
}

#[derive(Clone, Debug, Default)]
pub struct Row {
    pub high: f64,
    pub items: Vec<Item>,
}

/// One sheet.
#[derive(Clone, Debug, Default)]
pub struct Grid {
    pub title: Vec<Item>,
    pub notes: Vec<Item>,
    /// How wide its columns are, in points.
    pub wide: Vec<f64>,
    pub rows: Vec<Row>,
    /// How many of the first rows say what stands under them.
    pub top: usize,
    pub page: usize,
    /// Lines on the page part its columns.
    pub ruled: bool,
    /// Its columns were a guess, and some cells look as if two of them went together.
    pub guessed: Vec<(usize, Area)>,
}

/// A line of a cell: where it stands and what it says.
#[derive(Clone)]
struct Line {
    x0: f64,
    x1: f64,
    y: f64,
    size: f64,
    text: String,
    marks: String,
    look: Look,
    /// Its words, where their places are known.
    words: Vec<(String, f64, f64)>,
}

impl Line {
    /// Figures side by side that only a space parts: each is one of its own.
    fn figures(&self) -> bool {
        self.words.len() > 1
            && self.marks.is_empty()
            && self.words.iter().all(|w| figure(&w.0))
            && self.words.iter().filter(|w| w.0.chars().any(|c| c.is_numeric())).count() > 1
            // 38 (24.7%) is one.
            && !self.words.windows(2).any(|w| w[1].0.starts_with('(') && w[1].0.ends_with("%)") && !w[0].0.starts_with('(') && w[1].1 - w[0].2 < 0.7 * self.size)
            // 1 234 567 is one, unless its parts stand far from each other.
            && (self.words.windows(2).all(|w| w[1].1 - w[0].2 > 0.45 * self.size)
                || !self.words.iter().skip(1).all(|w| w.0.chars().count() == 3 && w.0.chars().all(char::is_numeric)))
    }

    /// The words from one place to another as a line.
    fn part(&self, from: f64, to: f64) -> Option<Self> {
        let held: Vec<&(String, f64, f64)> = self.words.iter().filter(|w| { let mid = f64::midpoint(w.1, w.2); mid >= from && mid < to }).collect();
        let (first, last) = (held.first()?, held.last()?);
        let marks = if std::ptr::eq(*last, &self.words[self.words.len() - 1]) { self.marks.clone() } else { String::new() };
        Some(Self {
            x0: first.1, x1: last.2, y: self.y, size: self.size, text: held.iter().map(|w| w.0.as_str()).collect::<Vec<_>>().join(" "), marks, look: self.look.clone(),
            words: held.into_iter().cloned().collect(),
        })
    }
}

/// What stands beside each other in a row, before the columns are known.
struct Part {
    x0: f64,
    x1: f64,
    item: Item,
}

/// A table on one page.
struct Found {
    page: usize,
    /// Where its columns are; none without lines around the cells.
    xs: Vec<f64>,
    rows: Vec<(f64, Vec<Part>)>,
    top: usize,
    area: Area,
}

const RAISED: [(char, char); 14] = [
    ('0', '⁰'), ('1', '¹'), ('2', '²'), ('3', '³'), ('4', '⁴'), ('5', '⁵'), ('6', '⁶'), ('7', '⁷'), ('8', '⁸'), ('9', '⁹'), ('+', '⁺'), ('-', '⁻'), ('(', '⁽'), (')', '⁾'),
];

fn raised(c: char) -> char {
    RAISED.iter().find(|r| r.0 == c).map_or(c, |r| r.1)
}

/// The lines of a paragraph; one behind tabs falls apart into its parts.
fn lines(p: &Para) -> Vec<Line> {
    let mut all: Vec<(char, usize)> = Vec::new();
    for (r, run) in p.runs.iter().enumerate() {
        all.extend(run.text.chars().map(|c| (c, r)));
    }
    let mut cuts = vec![0];
    if p.breaks.len() + 1 == p.lines.len() {
        cuts.extend(&p.breaks);
    }
    cuts.push(all.len());
    let whole = cuts.len() != p.lines.len() + 1;
    let mut out = Vec::new();
    // The words of a part of the text, with their places.
    let spots = |from: usize, to: usize| -> Vec<(String, f64, f64)> {
        let mut out: Vec<(String, f64, f64)> = Vec::new();
        for (n, s) in p.spots.iter().enumerate().filter(|(_, s)| s.0 >= from && s.0 < to) {
            let end = p.spots.get(n + 1).map_or(to, |s| s.0).min(to);
            let raw: String = all[s.0..end.min(all.len())].iter().filter(|c| c.0 != '\u{ad}' && p.runs[c.1].look.raised == 0).map(|c| c.0).collect();
            let text = raw.trim().to_owned();
            let close = s.0 > from && all.get(s.0 - 1).is_some_and(|c| !c.0.is_whitespace());
            match out.last_mut() {
                Some(o) if close => { o.0.push_str(&text); o.2 = s.2; }
                _ if text.is_empty() => {}
                _ => out.push((text, s.1, s.2)),
            }
        }
        out
    };
    let sign = p.sign.as_ref().map(|s| (s.0.iter().map(|r| r.text.as_str()).collect::<String>(), s.1));
    for (i, w) in cuts.windows(2).enumerate() {
        let held = &all[w[0].min(all.len())..w[1].min(all.len())];
        let (x0, x1, y) = if whole { (p.lines[0].0, p.lines.iter().map(|l| l.1).fold(0.0, f64::max), p.lines[0].2) } else { p.lines[i] };
        // Where the parts between tabs begin or end.
        let parts: Vec<&[(char, usize)]> = held.split(|c| c.0 == '\t').collect();
        let count = parts.len();
        let mut from = w[0];
        for (n, part) in parts.into_iter().enumerate() {
            let mut words = spots(from, from + part.len());
            from += part.len() + 1;
            let mut text = String::new();
            let mut marks = String::new();
            let mut weight: Vec<(usize, usize)> = Vec::new();
            for (c, r) in part {
                match *c {
                    '\u{ad}' | heads::NUMBER | heads::COUNT => {}
                    '\n' => text.push(' '),
                    c if p.runs[*r].look.raised > 0 => marks.push(raised(c)),
                    c => {
                        // Raised in the middle: it is part of the word.
                        text.push_str(&std::mem::take(&mut marks));
                        text.push(c);
                    }
                }
                match weight.iter_mut().find(|w| w.0 == *r) {
                    Some(w) => w.1 += 1,
                    None => weight.push((*r, 1)),
                }
            }
            let text = text.trim().to_owned();
            let marks = marks.trim().to_owned();
            if text.is_empty() && marks.is_empty() {
                continue;
            }
            let look = weight.iter().max_by_key(|w| w.1).map(|w| p.runs[w.0].look.clone()).unwrap_or_default();
            let long = text.chars().count() as f64 * 0.5 * p.size;
            let (a, b) = if let (Some(first), Some(last)) = (words.first(), words.last()) {
                (first.1, last.2)
            } else if count == 1 {
                (x0, x1)
            } else if n == 0 {
                (x0, (x0 + long).min(p.stops.first().map_or(x1, |s| s.at)))
            } else {
                match p.stops.get(n - 1) {
                    Some(s) if s.ends => (s.at - long, s.at),
                    Some(s) => (s.at, if n + 1 == count { x1 } else { (s.at + long).min(p.stops.get(n).map_or(x1, |s| s.at)) }),
                    None => (x0, x1),
                }
            };
            let (text, a) = match &sign {
                Some((s, at)) if i == 0 && n == 0 => {
                    words.insert(0, (s.trim().to_owned(), *at, *at + 0.5 * p.size));
                    (format!("{} {text}", s.trim()), at.min(a))
                }
                _ => (text, a),
            };
            out.push(Line { x0: a, x1: b.max(a + 1.0), y, size: p.size, text, marks, look, words });
        }
    }
    out
}

fn all_lines(pieces: &[Piece], out: &mut Vec<Line>) {
    for p in pieces {
        match p {
            Piece::Para(p) => out.extend(lines(p)),
            Piece::Table(t) => t.cells.iter().for_each(|c| all_lines(&c.pieces, out)),
            Piece::Picture(_) => {}
        }
    }
}

/// It reads as a figure: digits, and not much else.
#[must_use]
pub fn figure(text: &str) -> bool {
    let (mut digits, mut letters) = (0, 0);
    for c in text.chars() {
        if c.is_ascii_digit() || ('०'..='९').contains(&c) { digits += 1 } else if c.is_alphabetic() || nepali(c) { letters += 1 }
    }
    digits > 0 && letters <= 3 || digits == 0 && letters == 0 && matches!(text.trim(), "-" | "–" | "—" | "..." | "…" | "*")
}

/// A number and nothing else, or the sign for none.
fn strict(text: &str) -> bool {
    figure(text) && !text.chars().any(char::is_alphabetic)
}

/// Lines written as one text.
fn item(held: &[&Line], page: usize) -> Item {
    let mut runs: Vec<(String, Look)> = Vec::new();
    for l in held {
        if let Some((text, _)) = runs.last_mut() {
            // A word that was parted at the end of a line.
            if text.ends_with('\u{2010}') { text.pop(); } else { text.push(' '); }
        }
        if runs.last().is_none_or(|r| r.1 != l.look) {
            runs.push((String::new(), l.look.clone()));
        }
        if let Some((text, _)) = runs.last_mut() {
            text.push_str(&l.text);
            if !std::ptr::eq(*l, held[held.len() - 1]) {
                text.push_str(&l.marks);
            }
        }
    }
    let text: String = runs.iter().map(|r| r.0.as_str()).collect();
    let Some(first) = held.first() else { return Item { down: 1, across: 1, ..Item::default() } };
    let area = held.iter().fold([f64::MAX, f64::MAX, f64::MIN, f64::MIN], |a, l| {
        [a[0].min(l.x0), a[1].min(l.y - 0.8 * l.size), a[2].max(l.x1), a[3].max(l.y + 0.22 * l.size)]
    });
    Item { text, marks: held[held.len() - 1].marks.clone(), runs, look: first.look.clone(), lines: held.len(), page, area, down: 1, across: 1, ..Item::default() }
}

/// A line that begins with a digit, a currency before it or not.
fn counted(l: &Line) -> bool {
    l.text.trim_start_matches(|c: char| !c.is_alphanumeric()).starts_with(char::is_numeric)
}

/// The rows that the lines of one row of cells really are: more than one where figures stand under each other.
fn levels(cells: &[&[Line]]) -> Vec<f64> {
    // As many lines in every cell and on the same levels, and in one of them each begins with a digit.
    let held: Vec<&&[Line]> = cells.iter().filter(|c| !c.is_empty()).collect();
    if let [first, rest @ ..] = held.as_slice() {
        let even = first.len() > 1 && !rest.is_empty()
            && rest.iter().all(|c| c.len() == first.len() && c.iter().zip(first.iter()).all(|(a, b)| (a.y - b.y).abs() < 0.3 * a.size));
        if even && held.iter().any(|c| c.iter().all(counted)) {
            return first.iter().map(|l| l.y).collect();
        }
    }
    let columns: Vec<&&[Line]> = cells.iter().filter(|c| c.len() > 1 && c.iter().all(|l| strict(&l.text) || l.figures()) && c.windows(2).all(|w| w[1].y - w[0].y > 0.5 * w[1].size)).collect();
    let Some(most) = columns.iter().max_by_key(|c| c.len()) else { return Vec::new() };
    let mut ys: Vec<f64> = most.iter().map(|l| l.y).collect();
    // Two columns of figures say so, or one beside words of as many lines.
    let like = |c: &&[Line]| c.len() > 1 && c.iter().filter(|l| ys.iter().any(|y| (y - l.y).abs() < 0.4 * l.size)).count() * 4 >= 3 * c.len().min(ys.len());
    let count = cells.iter().filter(|c| like(c)).count();
    if count < 2 || count * 2 < cells.iter().filter(|c| !c.is_empty()).count() {
        return Vec::new();
    }
    // Lines of figures that this column has nothing for.
    for c in columns {
        for l in *c {
            if !ys.iter().any(|y| (y - l.y).abs() < 0.5 * l.size) {
                ys.push(l.y);
            }
        }
    }
    // Words above the first of them, or in another weight than those before, are a heading with a row of its own.
    let near = |ys: &[f64], l: &Line| ys.iter().any(|y| (y - l.y).abs() < 0.6 * l.size);
    let mut heads = Vec::new();
    for c in cells {
        for (i, l) in c.iter().enumerate().filter(|(_, l)| !near(&ys, l)) {
            let first = i == 0 && ys.iter().all(|y| *y > l.y);
            let other = i > 0 && c[i - 1].look.bold != l.look.bold;
            if (first || other) && c.get(i + 1).is_some_and(|n| near(&ys, n)) && !near(&heads, l) {
                heads.push(l.y);
            }
        }
    }
    ys.extend(heads);
    ys.sort_by(f64::total_cmp);
    ys
}

/// What stands side by side on one line as one, with all its words.
fn level(lines: Vec<Line>) -> Vec<Line> {
    let mut out: Vec<Line> = Vec::new();
    for l in lines {
        match out.last_mut() {
            Some(o) if (o.y - l.y).abs() < 0.3 * l.size && !o.words.is_empty() && !l.words.is_empty() && (l.x0 >= o.x1 - 0.5 || l.x1 <= o.x0 + 0.5) => {
                if !o.marks.is_empty() {
                    // They stay behind the word that they are of.
                    let marks = std::mem::take(&mut o.marks);
                    if let Some(w) = o.words.last_mut() { w.0.push_str(&marks); }
                }
                let after = l.x0 >= o.x1 - 0.5;
                if after { o.words.extend(l.words); o.marks = l.marks; } else { o.words.splice(0..0, l.words); }
                o.text = o.words.iter().map(|w| w.0.as_str()).collect::<Vec<_>>().join(" ");
                (o.x0, o.x1) = (o.x0.min(l.x0), o.x1.max(l.x1));
            }
            _ => out.push(l),
        }
    }
    out
}

/// Lines that stand beside each other and share no place from left to right.
fn beside<'a>(lines: &[&'a Line]) -> Vec<Vec<&'a Line>> {
    let mut sorted = lines.to_vec();
    sorted.sort_by(|a, b| a.x0.total_cmp(&b.x0));
    let mut out: Vec<(f64, Vec<&Line>)> = Vec::new();
    for l in sorted {
        match out.last_mut() {
            Some(o) if l.x0 < o.0 => { o.0 = o.0.max(l.x1); o.1.push(l); }
            _ => out.push((l.x1, vec![l])),
        }
    }
    out.into_iter().map(|mut o| { o.1.sort_by(|a, b| a.y.total_cmp(&b.y)); o.1 }).collect()
}

/// The parts of a line with wide places between them.
fn apart(l: &Line) -> Vec<Area> {
    let mut out: Vec<Area> = Vec::new();
    for w in &l.words {
        match out.last_mut() {
            Some(o) if !l.figures() && w.1 - o[2] < 1.6 * l.size => o[2] = o[2].max(w.2),
            _ => out.push([w.1, 0.0, w.2, 1.0]),
        }
    }
    out
}

/// Where a column between lines holds several side by side: the places to part it at.
fn inner(cells: &[(&Cell, Vec<Line>)], column: usize) -> Vec<f64> {
    let lines: Vec<&Line> = cells.iter().filter(|(c, _)| c.column == column && c.across == 1).flat_map(|(_, l)| l).collect();
    let split: Vec<Vec<Area>> = lines.iter().map(|l| apart(l)).filter(|a| a.len() > 1).collect();
    if split.len() < 2 || split.len() * 5 < lines.len() * 2 {
        return Vec::new();
    }
    strips(&split, split.len() / 8).into_iter().map(|(a, b)| f64::midpoint(a, b)).collect()
}

/// The cells with their lines. One without lines beside rows of others, with a line for each of them, falls apart into those.
fn apart_rows(t: &Table) -> Vec<(Cell, Vec<Line>)> {
    let top = t.top_rows();
    let mut out = Vec::new();
    for c in &t.cells {
        let mut lines = Vec::new();
        all_lines(&c.pieces, &mut lines);
        lines.sort_by(|a, b| a.y.total_cmp(&b.y).then(a.x0.total_cmp(&b.x0)));
        let mut lines = if t.ruled { level(lines) } else { lines };
        if let (true, Some(first)) = (c.turn != Turn::None, lines.first().cloned()) {
            // Words that run up or down are one line that fills the cell.
            let room = t.room(c);
            let text = lines.iter().map(|l| l.text.as_str()).collect::<Vec<_>>().join(" ");
            lines = vec![Line { x0: room[0] + 1.0, x1: room[2] - 1.0, y: room[3] - 2.0, size: (room[3] - room[1]).min(first.size), text, words: Vec::new(), ..first }];
        }
        let row = |l: &Line| t.ys.windows(2).position(|w| { let mid = l.y - 0.3 * l.size; mid >= w[0] && mid < w[1] });
        let rows: Vec<Option<usize>> = lines.iter().map(row).collect();
        let each = c.down > 2 && c.row >= top && lines.len() == c.down && rows.iter().enumerate().all(|(n, r)| *r == Some(c.row + n));
        if each {
            for (n, l) in lines.drain(..).enumerate() {
                let mut edges = c.edges;
                if n > 0 { edges[0] = None; }
                if n + 1 < c.down { edges[2] = None; }
                out.push((Cell { row: c.row + n, down: 1, edges, ..c.clone() }, vec![l]));
            }
        } else {
            out.push((c.clone(), lines));
        }
    }
    out
}

fn found(t: &Table, page: usize) -> Found {
    let mut rows = Vec::new();
    let mut top = t.top_rows();
    let cells = apart_rows(t);
    let all: Vec<(&Cell, Vec<Line>)> = cells.iter().map(|(c, lines)| (c, lines.iter().map(Line::clone).collect())).collect();
    // Columns with more columns in them, and where each begins from now on.
    let columns = t.xs.len() - 1;
    let cuts: Vec<Vec<f64>> = (0..columns).map(|c| if t.ruled { inner(&all, c) } else { Vec::new() }).collect();
    let mut start_of = vec![0];
    let mut xs = vec![t.xs[0]];
    for c in 0..columns {
        start_of.push(start_of[c] + cuts[c].len() + 1);
        xs.extend(&cuts[c]);
        xs.push(t.xs[c + 1]);
    }
    let rows_of = t.ys.len() - 1;
    let mut parted: Vec<Vec<f64>> = (0..rows_of).map(|r| levels(&all.iter().filter(|c| c.0.row == r && c.0.down == 1).map(|c| c.1.as_slice()).collect::<Vec<_>>())).collect();
    // A heading above the columns that a cell has within it is a row of its own.
    let headed: Vec<bool> = (0..rows_of).map(|r| {
        if !t.ruled || !parted[r].is_empty() { return false; }
        let over = all.iter().find_map(|(c, l)| {
            let cut = if c.row == r && c.down == 1 { &xs[start_of[c.column] + 1..start_of[c.column + c.across]] } else { return None };
            let (last, above) = l.split_last()?;
            let split = !cut.is_empty() && !above.is_empty() && apart(last).len() == cut.len() + 1 && above.iter().all(|l| apart(l).len() == 1 && cut.iter().any(|x| l.x0 < *x && l.x1 > *x));
            split.then(|| vec![above[0].y, last.y])
        });
        let found = over.is_some();
        if let Some(ys) = over { parted[r] = ys; }
        found
    }).collect();
    let mut row_of = vec![0];
    for (r, ys) in parted.iter().enumerate() {
        row_of.push(row_of[r] + ys.len().max(1));
    }
    for (r, ys) in parted.iter().enumerate() {
        let here: Vec<&(&Cell, Vec<Line>)> = all.iter().filter(|c| c.0.row == r).collect();
        let count = ys.len().max(1);
        if r < top && count > 1 {
            top = if headed[r] { top + 1 } else { 0 };
        }
        #[allow(clippy::cast_precision_loss)]
        let high = (t.ys[r + 1] - t.ys[r]) / count as f64;
        let start = rows.len();
        rows.extend((0..count).map(|_| (high, Vec::new())));
        for (cell, lines) in here {
            let room = t.room(cell);
            // One that goes on below stays one.
            let down = row_of[cell.row + cell.down] - row_of[cell.row];
            let over = headed[r] && cell.down == 1 && {
                start_of[cell.column + cell.across] - start_of[cell.column] < 2 || lines.len() < 2
            };
            let below = cell.down > 1 || over;
            let count = if below { 1 } else { count };
            for n in 0..count {
                let mine: Vec<&Line> = lines.iter().filter(|l| {
                    count == 1 || (0..count).min_by(|&a, &b| (ys[a] - l.y).abs().total_cmp(&(ys[b] - l.y).abs())) == Some(n)
                }).collect();
                let mut add = |mine: &[&Line], column: usize, across: usize, room: Area, ends: (bool, bool)| {
                    let mut item = item(mine, page);
                    if mine.is_empty() {
                        item.area = room;
                    }
                    (item.column, item.across, item.down, item.fill, item.edges) = (column, across, if below { down } else { 1 }, cell.fill, cell.edges);
                    if count > 1 {
                        if n > 0 { item.edges[0] = None; }
                        if n + 1 < count { item.edges[2] = None; }
                    }
                    if !ends.0 { item.edges[3] = None; }
                    if !ends.1 { item.edges[1] = None; }
                    item.align = match cell.pieces.first() { Some(Piece::Para(p)) => Some(p.align), _ => None };
                    item.turn = cell.turn;
                    item.inset = if mine.is_empty() { 0.0 } else { item.area[0] - room[0] };
                    let (x0, x1) = if mine.is_empty() { (room[0], room[2]) } else { (item.area[0], item.area[2]) };
                    rows[start + n].1.push(Part { x0, x1, item });
                };
                let first = start_of[cell.column];
                let across = start_of[cell.column + cell.across] - first;
                let cut = &xs[first + 1..first + across];
                // Without a line between them figures of two columns are in one cell. Words that lie on both sides of a
                // place keep it in one.
                let told = cell.across == 1 || t.ruled && mine.iter().any(|l| l.words.len() > 1) && mine.iter().all(|l| l.words.iter().all(|w| figure(&w.0)))
                    || t.ruled && mine.iter().any(|l| apart(l).len() > 2);
                let parted = told && !cut.is_empty() && !mine.is_empty() && mine.iter().all(|l| {
                    !l.words.is_empty() && cut.iter().all(|x| {
                        let before = l.words.iter().rev().find(|w| f64::midpoint(w.1, w.2) < *x);
                        let after = l.words.iter().find(|w| f64::midpoint(w.1, w.2) >= *x);
                        before.is_none_or(|w| w.2 < x + 1.0) && after.is_none_or(|w| w.1 > x - 1.0)
                            && (l.figures() || cell.across > 1 && apart(l).len() == 1 && before.zip(after).is_none() || before.zip(after).is_none_or(|(b, a)| a.1 - b.2 > 0.5 * l.size))
                    })
                });
                if parted {
                    let places: Vec<f64> = [&[room[0] - 50.0][..], cut, &[room[2] + 50.0]].concat();
                    let owned: Vec<Vec<Line>> = places.windows(2).map(|w| mine.iter().filter_map(|l| l.part(w[0], w[1])).collect()).collect();
                    for (k, own) in owned.iter().enumerate() {
                        let room = [if k == 0 { room[0] } else { cut[k - 1] }, room[1], if k == cut.len() { room[2] } else { cut[k] }, room[3]];
                        add(&own.iter().collect::<Vec<_>>(), first + k, 1, room, (k == 0, k == cut.len()));
                    }
                } else if !t.ruled && !mine.is_empty() {
                    for group in beside(&mine) {
                        if group.len() == 1 && group[0].figures() {
                            for w in &group[0].words {
                                let one = group[0].part(w.1, w.2);
                                add(&one.iter().collect::<Vec<_>>(), first, 1, room, (true, true));
                            }
                        } else {
                            add(&group, first, across, room, (true, true));
                        }
                    }
                } else {
                    // Where no line parts two columns, words in the middle of one of them are in that one.
                    let one = (across > 1 && t.ruled && !mine.is_empty()).then(|| {
                        let (x0, x1) = mine.iter().fold((f64::MAX, f64::MIN), |a, l| (a.0.min(l.x0), a.1.max(l.x1)));
                        let mid = f64::midpoint(x0, x1);
                        let off = |a: f64, b: f64| (mid - f64::midpoint(a, b)).abs() / (b - a).max(1.0);
                        (first..first + across).find(|&c| x0 >= xs[c] && x1 <= xs[c + 1] && off(xs[c], xs[c + 1]) < 0.12 && off(room[0], room[2]) > 0.2)
                    }).flatten();
                    if let Some(c) = one {
                        for k in first..first + across {
                            let part = [xs[k], room[1], xs[k + 1], room[3]];
                            add(if k == c { &mine } else { &[] }, k, 1, part, (k == first, k + 1 == first + across));
                        }
                    } else {
                        add(&mine, first, across, room, (true, true));
                    }
                }
            }
        }
    }
    Found { page, xs: if t.ruled { xs } else { Vec::new() }, rows, top, area: t.area() }
}

/// A row of parts between tabs, as a table of one row.
fn row(p: &Para, page: usize) -> Found {
    let held: Vec<Line> = lines(p).into_iter().flat_map(|l| if l.figures() { l.words.iter().filter_map(|w| l.part(w.1, w.2)).collect() } else { vec![l] }).collect();
    let parts = held.iter().map(|l| { let item = item(&[l], page); Part { x0: l.x0, x1: l.x1, item } }).collect();
    Found { page, xs: Vec::new(), rows: vec![(p.lead.max(1.3 * p.size), parts)], top: 0, area: p.area() }
}

enum Step<'a> {
    Table(Found),
    Words(&'a Para, usize),
    /// Parts of one line.
    Row(Found, &'a Para, usize),
    /// A few rows side by side, which may be the heading of the table below, and their words.
    Perhaps(Found, Vec<Step<'a>>),
}

/// Whether a table is one: more than a box around words, or words side by side.
fn real(t: &Table) -> bool {
    if t.xs.len() < 3 || t.ys.len() < 2 || !(t.ruled || t.data) {
        return false;
    }
    let mut held = 0;
    let mut long = 0;
    for c in &t.cells {
        let mut out = Vec::new();
        all_lines(&c.pieces, &mut out);
        let letters: usize = out.iter().map(|l| l.text.chars().count()).sum();
        held += usize::from(letters > 0);
        long += usize::from(letters > 200);
    }
    // Columns of running text are none.
    held >= 3 && (t.ruled || long * 3 < held)
}

fn walk<'a>(pieces: &'a [Piece], page: usize, out: &mut Vec<Step<'a>>) {
    for p in pieces {
        match p {
            Piece::Table(t) if real(t) => out.push(Step::Table(found(t, page))),
            Piece::Table(t) => {
                let mut cells: Vec<_> = t.cells.iter().collect();
                cells.sort_by_key(|c| (c.row, c.column));
                let mut inner = Vec::new();
                cells.into_iter().for_each(|c| walk(&c.pieces, page, &mut inner));
                if !t.ruled && t.xs.len() > 3 && t.ys.len() < 4 && inner.iter().all(|s| matches!(s, Step::Words(..))) {
                    out.push(Step::Perhaps(found(t, page), inner));
                } else {
                    out.extend(inner);
                }
            }
            Piece::Para(p) => out.push(Step::Words(p, page)),
            Piece::Picture(_) => {}
        }
    }
}

fn steps(sheets: &[Sheet]) -> Vec<Step<'_>> {
    let mut out = Vec::new();
    for (page, sheet) in sheets.iter().enumerate() {
        for c in sheet.bands.iter().flat_map(|b| &b.columns) {
            walk(&c.pieces, page, &mut out);
        }
    }
    out
}

/// Points of a list, whose signs look like a column.
fn listed(grid: &Grid) -> bool {
    let sign = |t: &str| t.chars().count() < 8 && (t.ends_with(['.', ')', ':']) || t.chars().all(|c| !c.is_alphanumeric()));
    let mut words = 0;
    for c in 0..grid.wide.len() {
        let held: Vec<&str> = grid.rows.iter().flat_map(|r| &r.items).filter(|i| i.column == c && !i.text.is_empty()).map(|i| i.text.trim()).collect();
        if held.iter().filter(|t| figure(t) && !sign(t)).count() > 1 {
            return false;
        }
        words += usize::from(held.iter().filter(|t| !sign(t)).count() * 2 > held.len() && held.len() > 1);
    }
    !grid.ruled && words < 2
}

/// The numbers along the sides of a chart: no word among them, and even steps from one to the next.
fn scale(grid: &Grid) -> bool {
    let items = || grid.rows.iter().flat_map(|r| &r.items).filter(|i| !i.text.is_empty());
    if grid.ruled || items().any(|i| i.text.chars().any(char::is_alphabetic)) {
        return false;
    }
    grid.rows.len() < 4 || (0..grid.wide.len()).all(|c| {
        let held: Vec<f64> = items().filter(|i| i.column == c).flat_map(|i| i.text.split(' ')).filter_map(|t| t.parse().ok()).collect();
        let step = held.get(1).zip(held.first()).map_or(0.0, |(b, a)| b - a);
        held.len() < 3 || held.windows(2).filter(|w| (w[1] - w[0] - step).abs() > 0.001).count() * 4 <= held.len()
    })
}

/// What a row says, to know it again.
fn said(row: &(f64, Vec<Part>)) -> String {
    row.1.iter().map(|p| p.item.text.as_str()).filter(|t| !t.is_empty()).collect::<Vec<_>>().join("|").to_lowercase()
}

/// Its columns are the same as those of another, wherever it stands on the page.
fn same(a: &[f64], b: &[f64]) -> bool {
    a.len() == b.len() && !a.is_empty() && a.iter().zip(b).all(|(p, q)| ((p - a[0]) - (q - b[0])).abs() < 6.0)
}

/// How the columns of two parts without lines agree: every column of the one stands under one of the other.
fn agree(a: &Found, b: &Found) -> bool {
    let spans = |f: &Found| -> Vec<Vec<Area>> { f.rows.iter().map(|r| r.1.iter().filter(|p| !p.item.text.is_empty()).map(|p| [p.x0, 0.0, p.x1, 1.0]).collect()).collect() };
    let (one, two) = (spans(a), spans(b));
    let count = |rows: &[Vec<Area>]| strips(rows, rows.len() / 8).len();
    let (n, m) = (count(&one), count(&two));
    let both: Vec<Vec<Area>> = one.into_iter().chain(two).collect();
    n.min(m) > 0 && count(&both) >= n.max(m).saturating_sub(usize::from(n.max(m) > 4)) && n.abs_diff(m) <= 1
}

/// One right under the other, from the same place to the same place.
fn close(a: &Found, b: &Found) -> bool {
    b.area[1] - a.area[3] < 12.0 && (a.area[0] - b.area[0]).abs() < 4.0 && (a.area[2] - b.area[2]).abs() < 4.0
}

/// One right under the other, from the same place to the same place, with most of the columns.
fn touch(a: &Found, b: &Found) -> bool {
    let spans = |f: &Found| -> Vec<Vec<Area>> { f.rows.iter().map(|r| r.1.iter().filter(|p| !p.item.text.is_empty()).map(|p| [p.x0, 0.0, p.x1, 1.0]).collect()).collect() };
    let (one, two) = (spans(a), spans(b));
    let count = |rows: &[Vec<Area>]| strips(rows, rows.len() / 8).len();
    let least = count(&one).min(count(&two));
    let both: Vec<Vec<Area>> = one.into_iter().chain(two).collect();
    close(a, b) && least > 0 && count(&both) * 5 >= least * 3
}

/// The rows of a small table without lines as those of the one right below it, when each part stands over a column.
fn headings(old: &Found, new: &Found) -> Option<Vec<(f64, Vec<Part>)>> {
    let gap = new.area[1] - old.area[3];
    if !old.xs.is_empty() || new.xs.len() < 4 || new.top > 0 || old.page != new.page || old.rows.len() > 3 || !(-3.0..30.0).contains(&gap) {
        return None;
    }
    let mut rows = Vec::new();
    for (high, parts) in &old.rows {
        let mut row: Vec<Part> = Vec::new();
        for p in parts.iter().filter(|p| !p.item.text.is_empty()) {
            let mid = f64::midpoint(p.x0, p.x1);
            let column = new.xs.windows(2).position(|w| mid >= w[0] && mid < w[1])?;
            if row.iter().any(|o| o.item.column == column) || p.x0 < new.xs[column] - 6.0 || p.x1 > new.xs[column + 1] + 6.0 {
                return None;
            }
            row.push(Part { x0: p.x0, x1: p.x1, item: Item { column, across: 1, down: 1, inset: 0.0, ..p.item.clone() } });
        }
        rows.push((*high, row));
    }
    (rows.iter().map(|r| r.1.len()).max() > Some(2)).then_some(rows)
}

/// The sheets of a document.
#[must_use]
pub fn grids(read: &Read) -> Vec<Grid> {
    let steps = steps(&read.sheets);
    // Rows of parts beside a table without lines belong to it.
    let mut all: Vec<Step> = Vec::new();
    for step in steps {
        let named = |t: &str| ["table", "exhibit", "figure", "fig.", "तालिका", "चार्ट", "अनुसूची", "सारणी"].iter().any(|w| t.trim_start().to_lowercase().starts_with(w));
        let tabbed = matches!(&step, Step::Words(p, _) if !p.stops.is_empty() && (p.stops.len() > 2 || !p.stops.iter().any(|s| s.dots)) && p.lines.len() == 1 && !(p.stops.len() == 1 && named(&p.text())));
        let step = match step { Step::Words(p, page) if tabbed => Step::Row(row(p, page), p, page), s => s };
        // One row that is set apart only by its lines.
        let sure = !matches!(&step, Step::Perhaps(..)) && !matches!(all.last(), Some(Step::Perhaps(..)));
        if let Step::Table(new) | Step::Row(new, ..) | Step::Perhaps(new, _) = &step
            && let Some(Step::Table(old) | Step::Row(old, ..) | Step::Perhaps(old, _)) = all.last_mut()
            && (sure || close(old, new))
            && old.page == new.page && old.xs.is_empty() && new.xs.is_empty()
            && new.area[1] - old.area[3] < 30.0 && new.area[1] > old.area[1]
            && (old.rows.len() < 3 || new.rows.len() < 3 || agree(old, new) || touch(old, new))
        {
            let (Step::Table(new) | Step::Row(new, ..) | Step::Perhaps(new, _)) = step else { continue };
            let Some(Step::Table(mut old) | Step::Row(mut old, ..) | Step::Perhaps(mut old, _)) = all.pop() else { continue };
            old.rows.extend(new.rows);
            old.area[2] = old.area[2].max(new.area[2]);
            old.area[3] = new.area[3];
            all.push(Step::Table(old));
            continue;
        }
        // Words above the columns of a table, in a box of their own.
        if let Step::Table(new) = &step
            && let Some(Step::Table(old) | Step::Perhaps(old, _) | Step::Row(old, ..)) = all.last()
            && let Some(rows) = headings(old, new)
        {
            let Step::Table(mut new) = step else { continue };
            new.top = rows.len();
            new.area[1] = old.area[1];
            new.rows.splice(0..0, rows);
            all.pop();
            all.push(Step::Table(new));
            continue;
        }
        all.push(step);
    }
    let all = all.into_iter().flat_map(|s| match s {
        Step::Perhaps(_, words) => words,
        Step::Row(_, p, page) => vec![Step::Words(p, page)],
        s => vec![s],
    });
    let mut out: Vec<(Grid, Vec<Found>)> = Vec::new();
    let mut before: Vec<(&Para, usize)> = Vec::new();
    // What stood above the table before, to know it again on the next page.
    let mut titles: Vec<String> = Vec::new();
    for step in all {
        match step {
            Step::Perhaps(..) | Step::Row(..) => {}
            Step::Words(p, page) => before.push((p, page)),
            Step::Table(new) => {
                let words: Vec<String> = before.iter().map(|b| b.0.text().trim().to_lowercase()).filter(|t| !t.is_empty()).collect();
                let goes = |t: &String| titles.contains(t) || ["contd", "cont'd", "cont\u{2019}d", "continued", "क्रमश"].iter().any(|w| t.contains(w)) && t.chars().count() < 80;
                if let Some((_, parts)) = out.last_mut()
                    && let Some(last) = parts.last()
                    && let Some(first) = parts.first()
                    && last.page + 1 == new.page && words.iter().all(goes)
                    && (if new.xs.is_empty() { last.xs.is_empty() && agree(last, &new) } else { same(&last.xs, &new.xs) })
                {
                    // The rows at its top that stand on every page are there once.
                    let mut new = new;
                    let again = new.rows.iter().zip(&first.rows).take(6).take_while(|(a, b)| !said(a).is_empty() && said(a) == said(b)).count();
                    if again < new.rows.len() {
                        new.rows.drain(..again);
                    }
                    parts.push(new);
                    before.clear();
                    continue;
                }
                // Under a line or two of words the same columns go on.
                let near = before.iter().all(|b| b.0.lines.len() == 1 && b.0.text().chars().count() < 90);
                if let Some((_, parts)) = out.last_mut()
                    && let Some(last) = parts.last_mut()
                    && last.page == new.page && (before.len() < 3 || last.rows.len() == 1 && before.len() < 2) && near && new.area[1] > last.area[1] && new.area[1] - last.area[3] < 60.0
                    && (if new.xs.is_empty() { last.xs.is_empty() && agree(last, &new) } else { same(&last.xs, &new.xs) })
                {
                    for (p, page) in before.drain(..) {
                        let held = lines(p);
                        let mut one = item(&held.iter().collect::<Vec<_>>(), page);
                        one.across = if last.xs.is_empty() { 1 } else { last.xs.len() - 1 };
                        one.align = Some(p.align);
                        last.rows.push((1.4 * p.size, vec![Part { x0: one.area[0], x1: one.area[2], item: one }]));
                    }
                    last.rows.extend(new.rows);
                    last.area[3] = new.area[3];
                    continue;
                }
                titles.clone_from(&words);
                let mut grid = Grid { page: new.page, ..Grid::default() };
                // The short lines right above it.
                let mut low = new.area[1];
                // Also those that the pages around it have in the same place.
                let over = before.first().map_or(new.area[1], |b| b.0.area()[1]);
                let head = read.sheets[new.page].head.pieces.iter().filter_map(|p| if let Piece::Para(p) = p { Some((p, new.page)) } else { None })
                    .filter(|(p, _)| over - p.area()[3] < 14.0);
                for (p, page) in head.chain(before.drain(..)).collect::<Vec<_>>().into_iter().rev() {
                    let a = p.area();
                    if page != new.page || grid.title.len() > 3 || p.lines.len() > 3 || p.text().chars().count() > 200 || low - a[3] > 30.0 || a[3] > low + 3.0 {
                        break;
                    }
                    low = a[1];
                    let held = lines(p);
                    let mut one = item(&held.iter().collect::<Vec<_>>(), page);
                    one.align = Some(p.align);
                    grid.title.insert(0, one);
                }
                out.push((grid, vec![new]));
            }
        }
        // A note right under a table.
        if let (Some((grid, parts)), [(p, page)]) = (out.last_mut(), before.as_slice())
            && let Some(last) = parts.last()
            && *page == last.page && grid.notes.len() < 4
        {
            let a = p.area();
            let text = p.text();
            let start = text.trim_start().to_lowercase();
            let told = ["note", "source", "*", "†", "‡", "+", "§", "#", "स्रोत", "श्रोत", "नोट", "टिप्पणी", "द्रष्टव्य"].iter().any(|w| start.starts_with(w)) || !grid.notes.is_empty() && p.size < 9.5;
            let under = grid.notes.last().map_or(last.area[3], |n| n.area[3]);
            if told && a[1] - under < 25.0 && a[1] > under - 4.0 && text.chars().count() < 600 {
                let held = lines(p);
                grid.notes.push(item(&held.iter().collect::<Vec<_>>(), *page));
                before.clear();
            }
        }
    }
    // One row alone is a line of words.
    out.into_iter().filter(|(_, parts)| parts.iter().map(|p| p.rows.len()).sum::<usize>() > 1).filter_map(|(grid, parts)| laid(grid, parts)).filter(|g| g.wide.len() > 1 && !listed(g) && !scale(g)).collect()
}

/// Gives the parts of a table their columns.
fn laid(mut grid: Grid, parts: Vec<Found>) -> Option<Grid> {
    let ruled = !parts[0].xs.is_empty();
    grid.ruled = ruled;
    if ruled {
        grid.top = parts[0].top;
        grid.wide = parts[0].xs.windows(2).map(|w| w[1] - w[0]).collect();
        for (high, row) in parts.into_iter().flat_map(|p| p.rows) {
            grid.rows.push(Row { high, items: row.into_iter().map(|p| p.item).collect() });
        }
        trim(&mut grid);
        return (!grid.rows.is_empty()).then_some(grid);
    }
    grid.top = parts[0].top;
    let mut rows: Vec<(f64, Vec<Part>)> = parts.into_iter().flat_map(|p| p.rows).collect();
    let spans: Vec<Vec<Area>> = rows.iter().map(|r| r.1.iter().filter(|p| !p.item.text.is_empty()).map(|p| [p.x0, 0.0, p.x1, 1.0]).collect()).collect();
    let cuts = strips(&spans, spans.len() / 8);
    let left = spans.iter().flatten().map(|a| a[0]).fold(f64::MAX, f64::min);
    let right = spans.iter().flatten().map(|a| a[2]).fold(f64::MIN, f64::max);
    if cuts.is_empty() || right <= left {
        return None;
    }
    let mut xs = vec![left];
    // Where the fewest parts lie across, and nearest to where the next column begins.
    let crossed = |x: f64| spans.iter().flatten().filter(|a| a[0] < x - 0.2 && a[2] > x + 0.2).count();
    let cuts: Vec<f64> = cuts.iter().map(|(a, b)| {
        let best = if b - a > 8.0 { b - 4.0 } else { f64::midpoint(*a, *b) };
        #[allow(clippy::cast_possible_truncation, clippy::cast_sign_loss, clippy::cast_precision_loss)]
        let all = (0..=((b - a) / 0.5) as usize).map(|i| a + 0.5 * i as f64).chain([best]);
        all.min_by(|p, q| crossed(*p).cmp(&crossed(*q)).then((p - best).abs().total_cmp(&(q - best).abs()))).unwrap_or(best)
    }).collect();
    xs.extend(&cuts);
    xs.push(right);
    grid.wide = xs.windows(2).map(|w| w[1] - w[0]).collect();
    let columns = grid.wide.len();
    for (high, row) in &mut rows {
        let mut items: Vec<Item> = Vec::new();
        row.sort_by(|a, b| a.x0.total_cmp(&b.x0));
        for p in row.drain(..) {
            let mut one = p.item;
            if one.text.is_empty() && one.fill.is_none() && one.edges.iter().all(Option::is_none) {
                continue;
            }
            // The column that it begins in, and over how many it goes.
            let first = cuts.iter().filter(|c| **c <= p.x0 + 0.7).count();
            let last = cuts.iter().filter(|c| **c < p.x1 - 0.7).count().max(first);
            one.column = first.min(columns - 1);
            one.across = last.min(columns - 1) - one.column + 1;
            one.down = 1;
            one.inset = p.x0 - xs[one.column];
            // Empty ones only bring their ground and edges.
            if let Some(o) = items.iter_mut().find(|o| o.column < one.column + one.across && one.column < o.column + o.across) {
                if o.text.is_empty() {
                    let (fill, edges) = (o.fill, o.edges);
                    *o = Item { fill: one.fill.or(fill), edges: std::array::from_fn(|i| one.edges[i].or(edges[i])), ..one };
                } else if !one.text.is_empty() {
                    // Two that share a column: they stay together, and a person should look.
                    if o.across.max(one.across) < 3 && figure(&o.text) && figure(&one.text) {
                        grid.guessed.push((one.page, one.area));
                    }
                    let end = (o.column + o.across).max(one.column + one.across);
                    o.text = format!("{} {}", o.text, one.text);
                    if let Some(r) = o.runs.last_mut() { r.0.push(' '); }
                    o.runs.extend(one.runs);
                    o.marks = one.marks;
                    o.across = end - o.column;
                }
                continue;
            }
            items.push(one);
        }
        grid.rows.push(Row { high: *high, items });
    }
    for one in grid.rows.iter().flat_map(|r| &r.items) {
        // Figures with a gap between them were in one part already.
        let held: Vec<&str> = one.text.split_whitespace().collect();
        if one.across == 1 && held.len() > 1 && held.iter().all(|t| figure(t) && t.chars().filter(char::is_ascii_digit).count() > 2) {
            grid.guessed.push((one.page, one.area));
        }
    }
    // Without lines around it each cell stands where its column begins or ends.
    for c in 0..columns {
        let held: Vec<f64> = grid.rows.iter().flat_map(|r| &r.items).filter(|i| i.column == c && i.across == 1 && !i.text.is_empty()).map(|i| i.inset).collect();
        let least = held.iter().copied().fold(f64::MAX, f64::min);
        for i in grid.rows.iter_mut().flat_map(|r| &mut r.items).filter(|i| i.column == c) {
            i.inset = (i.inset - least).max(0.0);
        }
    }
    trim(&mut grid);
    let filled = grid.rows.iter().filter(|r| r.items.iter().filter(|i| !i.text.is_empty()).count() > 1).count();
    (filled > 1).then_some(grid)
}

/// Takes rows and columns out in which nothing is.
fn trim(grid: &mut Grid) {
    let held = |i: &Item| !i.text.is_empty() || !i.marks.is_empty();
    // Rows at the end, and those in between that no line or ground makes more than a gap.
    let spanned: Vec<bool> = (0..grid.rows.len()).map(|r| grid.rows.iter().enumerate().any(|(q, row)| q < r && row.items.iter().any(|i| q + i.down > r))).collect();
    let mut keep: Vec<bool> = grid.rows.iter().zip(&spanned).map(|(r, s)| *s || r.items.iter().any(|i| held(i) || i.fill.is_some() || i.edges.iter().any(Option::is_some))).collect();
    let first = grid.rows.iter().position(|r| r.items.iter().any(held)).unwrap_or(grid.rows.len());
    let last = grid.rows.iter().rposition(|r| r.items.iter().any(held)).map_or(0, |r| r + 1);
    let fixed = grid.rows.iter().any(|r| r.items.iter().any(|i| i.down > 1));
    for (r, k) in keep.iter_mut().enumerate() {
        *k = if r < first { fixed } else if r < last { *k || fixed } else { fixed && spanned[r] };
    }
    let mut it = keep.iter();
    let gone = keep[..grid.top.min(keep.len())].iter().filter(|k| !**k).count();
    grid.top -= gone;
    grid.rows.retain(|_| *it.next().unwrap_or(&true));
    // Columns that hold nothing, most often the room between two lines.
    let mut c = 0;
    while c < grid.wide.len() {
        let used = grid.rows.iter().flat_map(|r| &r.items).any(|i| i.column == c && held(i));
        if used || grid.wide.len() == 1 {
            c += 1;
            continue;
        }
        let over = grid.rows.iter().flat_map(|r| &r.items).any(|i| i.across > 1 && i.column < c && i.column + i.across > c && held(i));
        let narrow = grid.wide[c] < 14.0;
        if !narrow && (over || c + 1 < grid.wide.len()) {
            c += 1;
            continue;
        }
        let wide = grid.wide.remove(c);
        if c > 0 { grid.wide[c - 1] += wide; }
        for row in &mut grid.rows {
            row.items.retain_mut(|i| {
                if i.column == c && i.across == 1 {
                    return false;
                }
                if i.column <= c && i.column + i.across > c {
                    i.across -= 1;
                } else if i.column > c {
                    i.column -= 1;
                }
                true
            });
        }
    }
}
