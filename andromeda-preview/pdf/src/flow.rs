//! What a page says, in the order it is read, with the place of each word: for reading it aloud, and for showing it as
//! text that flows. The head and foot that the pages share, and their numbers, are left out.

use crate::doc::Doc;
use crate::edit::layout::Align;
use crate::office::flat::flat;
use crate::office::heads::{Heads, glance, heads};
use crate::office::page::{Area, Band, Column, Para, Piece, Sheet, Why, joined, read, within};
use crate::office::table::Table;
use std::collections::HashMap;
use std::ops::Range;

/// How many pages are looked at together for the head and foot they share.
const TOGETHER: usize = 8;

/// What stands between a part and the one before it.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum After {
    /// It begins a paragraph, or the row of a table.
    Break,
    /// It goes on in the next cell of a row.
    Cell,
    /// Nothing: the sentence goes on in the next column.
    Same,
}

/// A paragraph, a line that stands alone or the words of a cell.
#[derive(Clone, Debug, PartialEq)]
pub struct Said {
    pub after: After,
    pub text: String,
    pub words: Vec<Spoken>,
}

/// A word, or its part on one line.
#[derive(Clone, Debug, PartialEq)]
pub struct Spoken {
    /// Its bytes in the text.
    pub at: Range<usize>,
    /// In points from the top left of the page as it shows.
    pub area: Area,
}

/// What a block of flowing text is.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Kind {
    Text,
    /// How large it stands beside the text: from 1, the largest, to 4, which has its size and is only heavier.
    Heading(u8),
    /// Its bullet or number begins the text.
    Item,
    /// Small print from the foot of the page.
    Note,
    /// A table, a picture or a page nobody can read: it shows as it is in the document. Its words, if it has any, are in
    /// the text.
    Figure,
}

/// Bytes of a text that look different.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Span {
    pub at: Range<usize>,
    pub bold: bool,
    pub italic: bool,
}

/// A part of the document that stands by itself, whatever the width.
#[derive(Clone, Debug, PartialEq)]
pub struct Block {
    pub kind: Kind,
    pub align: Align,
    /// In points from the top left of the page as it shows.
    pub area: Area,
    pub text: String,
    pub words: Vec<Spoken>,
    pub spans: Vec<Span>,
}

/// The pages of a document as they are read, one after the other.
#[derive(Default)]
pub struct Flow {
    /// What these pages share at their tops and feet.
    known: Option<(Range<usize>, Vec<Heads>)>,
    /// How many fields each page has.
    fields: Option<Vec<usize>>,
    /// How large the letters of the text are around pages that say little.
    sizes: HashMap<usize, f64>,
}

impl Flow {
    /// What page `index` says. Nothing for one that is not there or is only a picture.
    pub fn page(&mut self, doc: &Doc, index: usize) -> Vec<Said> {
        self.sheet(doc, index).map_or_else(Vec::new, |(sheet, _)| said(&sheet))
    }

    /// Page `index` as blocks that flow.
    pub fn blocks(&mut self, doc: &Doc, index: usize) -> Vec<Block> {
        let Some((sheet, body)) = self.sheet(doc, index) else { return Vec::new() };
        let fields = self.fields.get_or_insert_with(|| {
            let mut count = vec![0; doc.pages().len()];
            for field in crate::form::fields(doc) {
                if let Some(n) = count.get_mut(field.page as usize) {
                    *n += 1;
                }
            }
            count
        });
        blocks(&sheet, body, fields.get(index).copied().unwrap_or(0))
    }

    /// How large most letters are: on the page, or on the pages around one that says little.
    fn body(&mut self, doc: &Doc, index: usize, sheet: &Sheet) -> f64 {
        let mut count = HashMap::new();
        for column in sheet.bands.iter().flat_map(|b| &b.columns) {
            letters(&column.pieces, &mut count);
        }
        if count.values().sum::<usize>() >= 600 {
            return most(&count);
        }
        let start = index / TOGETHER * TOGETHER;
        *self.sizes.entry(start).or_insert_with(|| {
            let mut count = HashMap::new();
            for page in doc.pages().iter().skip(start).take(TOGETHER) {
                for line in crate::edit::layout::read(doc, page).blocks.iter().flat_map(|b| &b.lines) {
                    *count.entry(half(line.size)).or_default() += line.words.iter().map(|w| w.letters.len()).sum::<usize>();
                }
            }
            most(&count)
        })
    }

    /// What is on a page, and how large the letters of its text are.
    fn sheet(&mut self, doc: &Doc, index: usize) -> Option<(Sheet, f64)> {
        let pages = doc.pages();
        if index >= pages.len() {
            return None;
        }
        if !self.known.as_ref().is_some_and(|(range, _)| range.contains(&index)) {
            // One more on both sides: a page alone shares nothing.
            let start = index / TOGETHER * TOGETHER;
            let range = start..(start + TOGETHER).min(pages.len());
            let wide = start.saturating_sub(1)..(range.end + 1).min(pages.len());
            let glances: Vec<_> = pages[wide.clone()].iter().map(|page| glance(doc, page)).collect();
            let found = heads(&glances).into_iter().skip(start - wide.start).take(range.len()).collect();
            self.known = Some((range, found));
        }
        let (range, heads) = self.known.as_ref()?;
        let none = Heads::default();
        let heads = heads.get(index - range.start).unwrap_or(&none);
        // What was filled in is read with the rest.
        let filled = flat(doc, &[index]).ok().flatten();
        let flat = filled.as_ref().unwrap_or(doc);
        let page = flat.pages().get(index).copied()?;
        let mut sheet = read(flat, &page, heads).0;
        let body = self.body(doc, index, &sheet);
        // "Chapter 1" and "Chapter 2" at the same place look like the head of the pages, but they begin their text.
        let title = |p: &Piece| {
            let Piece::Para(p) = p else { return false };
            let text = p.text();
            p.size > 1.3 * body && text.chars().any(char::is_numeric) && text.chars().filter(|c| c.is_alphabetic()).count() > 2
        };
        let (titles, head) = std::mem::take(&mut sheet.head.pieces).into_iter().partition::<Vec<_>, _>(title);
        sheet.head.pieces = head;
        if sheet.bands.is_empty() && !titles.is_empty() {
            sheet.bands.push(Band { y0: 0.0, y1: sheet.size.1, columns: vec![Column { x0: 0.0, x1: sheet.size.0, pieces: Vec::new() }] });
        }
        if let Some(column) = sheet.bands.first_mut().and_then(|b| b.columns.first_mut()) {
            column.pieces.splice(0..0, titles);
        }
        Some((sheet, body))
    }
}

/// What a column says, and the small print at its foot, which would stand in the middle of a sentence.
fn parted(all: &[Piece]) -> (&[Piece], &[Piece]) {
    let size = |p: &Piece| if let Piece::Para(p) = p { Some(p.size) } else { None };
    let mut sizes: Vec<f64> = all.iter().filter_map(|p| if let Piece::Para(p) = p { Some(vec![p.size; p.lines.len()]) } else { None }).flatten().collect();
    sizes.sort_by(f64::total_cmp);
    let usual = sizes.get(sizes.len() / 2).copied().unwrap_or(0.0);
    let small = all.iter().rev().take_while(|p| size(p).is_some_and(|s| s < 0.93 * usual)).count();
    all.split_at(all.len() - small)
}

fn said(sheet: &Sheet) -> Vec<Said> {
    let mut out: Vec<Said> = Vec::new();
    let mut notes = Vec::new();
    for column in sheet.bands.iter().flat_map(|b| &b.columns) {
        let (text, small) = parted(&column.pieces);
        let before = out.len();
        pieces(text, After::Break, &mut out);
        join(&mut out, before);
        pieces(small, After::Break, &mut notes);
    }
    out.extend(notes);
    out
}

/// Lets the text at `at` go on where the one before it was left open.
fn join(out: &mut [Said], at: usize) {
    if at > 0 && at < out.len() && goes_on(&out[at - 1].text, &out[at].text) {
        out[at].after = After::Same;
    }
}

/// A size in half points.
#[allow(clippy::cast_possible_truncation)]
fn half(size: f64) -> i64 {
    (size * 2.0).round() as i64
}

#[allow(clippy::cast_precision_loss)]
fn most(count: &HashMap<i64, usize>) -> f64 {
    count.iter().max_by_key(|&(&size, &n)| (n, size)).map_or(11.0, |(&size, _)| size as f64 / 2.0)
}

fn letters(all: &[Piece], count: &mut HashMap<i64, usize>) {
    for piece in all {
        match piece {
            Piece::Para(p) => p.runs.iter().for_each(|r| *count.entry(half(r.look.size)).or_default() += r.text.chars().count()),
            Piece::Table(t) => t.cells.iter().for_each(|c| letters(&c.pieces, count)),
            Piece::Picture(_) => {}
        }
    }
}

/// How far a paragraph stands out from text of size `body`; 0 for one that is text.
fn standing(p: &Para, body: f64) -> u8 {
    if p.lines.len() > 3 || !p.stops.is_empty() {
        return 0;
    }
    let text = p.text();
    let text = text.trim();
    let (count, letters) = (text.chars().count(), text.chars().filter(|c| c.is_alphabetic()).count());
    let Some(last) = text.chars().last() else { return 0 };
    if count > 160 || letters < 2 || matches!(last, ',' | ';') || matches!(last, '.' | '।') && p.lines.len() > 1 {
        return 0;
    }
    let mut held = p.runs.iter().filter(|r| r.text.chars().any(char::is_alphanumeric)).peekable();
    let Some(first) = held.peek().map(|r| r.look.size) else { return 0 };
    let (even, bold) = held.fold((true, true), |(even, bold), r| (even && (r.look.size - first).abs() < 0.3, bold && r.look.bold));
    let larger = if even { p.size / body } else { 1.0 };
    // Bold words alone may also be a sentence that matters.
    let sentence = text.chars().find(|c| c.is_alphanumeric()).is_some_and(char::is_lowercase) || matches!(last, '.' | '।') && count > 40 || count > 110;
    match larger {
        l if l >= 1.7 => 1,
        l if l >= 1.35 => 2,
        l if l > 1.12 => 3,
        l if l > 0.93 && bold && !sentence => 4,
        _ => 0,
    }
}

/// Whether a sentence that one text begins ends in the other.
#[must_use]
pub fn goes_on(one: &str, next: &str) -> bool {
    let open = one.trim_end().chars().next_back().is_some_and(|c| c.is_alphanumeric() || matches!(c, ',' | ';' | '-' | '(' | '\u{900}'..='\u{963}'));
    let first = next.chars().find(|c| c.is_alphanumeric());
    open && first.is_some_and(|c| c.is_alphabetic() && !c.is_uppercase())
}

fn pieces(all: &[Piece], mut after: After, out: &mut Vec<Said>) {
    for piece in all {
        match piece {
            Piece::Para(p) => {
                if let Some(one) = spoken(p, after) {
                    out.push(one);
                    after = After::Break;
                }
            }
            Piece::Table(t) => table(t, out),
            Piece::Picture(_) => {}
        }
    }
}

fn table(t: &Table, out: &mut Vec<Said>) {
    let mut cells: Vec<_> = t.cells.iter().collect();
    cells.sort_by_key(|c| (c.row, c.column));
    let mut row = None;
    for cell in cells {
        let before = out.len();
        pieces(&cell.pieces, if t.data && row == Some(cell.row) { After::Cell } else { After::Break }, out);
        if out.len() > before {
            // Columns of text can look like the cells of one row.
            if !t.data && row == Some(cell.row) {
                join(out, before);
            }
            row = Some(cell.row);
        }
    }
}

/// A paragraph without what only a page needs: hyphens where a line ends, dots that lead to a number.
fn spoken(p: &Para, after: After) -> Option<Said> {
    let (text, words, _) = plain(p, false)?;
    Some(Said { after, text, words })
}

/// A letter with the accent that stands before it.
fn accented(accent: char, letter: char) -> Option<char> {
    let (from, to) = match accent {
        '\u{b4}' => ("AEIOUYaeiouyCNSZLRcnszlrı", "ÁÉÍÓÚÝáéíóúýĆŃŚŹĹŔćńśźĺŕí"),
        '`' => ("AEIOUaeiouı", "ÀÈÌÒÙàèìòùì"),
        '\u{2c6}' | '^' => ("AEIOUaeiouı", "ÂÊÎÔÛâêîôûî"),
        '\u{a8}' => ("AEIOUYaeiouyı", "ÄËÏÖÜŸäëïöüÿï"),
        '\u{2dc}' => ("ANOano", "ÃÑÕãñõ"),
        '\u{2c7}' => ("CDENRSTZcenrsz", "ČĎĚŇŘŠŤŽčěňřšž"),
        '\u{2da}' => ("AUau", "ÅŮåů"),
        '\u{2dd}' => ("OUou", "ŐŰőű"),
        '\u{b8}' => ("CScs", "ÇŞçş"),
        _ => return None,
    };
    from.chars().position(|c| c == letter).and_then(|i| to.chars().nth(i))
}

/// The text of a paragraph with the places of its words and what looks different in it. `bullet`: one that is no number
/// is kept too.
fn plain(p: &Para, bullet: bool) -> Option<(String, Vec<Spoken>, Vec<Span>)> {
    let mut text = String::new();
    // A number is said, a bullet is not.
    if let Some((sign, _)) = &p.sign {
        let sign: String = sign.iter().map(|r| r.text.as_str()).collect();
        if bullet && !sign.chars().any(char::is_alphanumeric) {
            // It is often a sign of a font of its own.
            text = "\u{2022} ".into();
        } else if sign.chars().any(char::is_alphanumeric) {
            text = sign.trim().to_owned() + " ";
        }
    }
    let mut starts = Vec::new();
    let mut dots = 0;
    let mut spans: Vec<Span> = Vec::new();
    let mut accent = None;
    let mut letters = p.runs.iter().flat_map(|r| r.text.chars()).peekable();
    while let Some(c) = letters.next() {
        starts.push(text.len());
        // Files made with TeX put an accent before its letter, as a sign of its own.
        if let Some(one) = accent.take().and_then(|a| accented(a, c)) {
            text.push(one);
            continue;
        }
        if letters.peek().is_some_and(|&next| accented(c, next).is_some()) {
            accent = Some(c);
            continue;
        }
        dots = if c == '.' || c == '…' { dots + 1 } else { 0 };
        match c {
            '\u{ad}' => {}
            '\t' | '\n' | '\u{a0}' | ' ' => {
                if !text.is_empty() && !text.ends_with(' ') {
                    text.push(' ');
                }
            }
            '.' if dots > 3 => {}
            c if c.is_control() || ('\u{e000}'..='\u{f8ff}').contains(&c) || c == '\u{fffd}' => {}
            c => text.push(c),
        }
    }
    starts.push(text.len());
    let mut from = 0;
    for run in &p.runs {
        let to = from + run.text.chars().count();
        let at = starts[from]..starts[to];
        from = to;
        let look = &run.look;
        if at.is_empty() || !(look.bold || look.italic) {
            continue;
        }
        match spans.last_mut() {
            Some(last) if last.at.end == at.start && last.bold == look.bold && last.italic == look.italic => last.at.end = at.end,
            _ => spans.push(Span { at, bold: look.bold, italic: look.italic }),
        }
    }
    if !text.chars().any(char::is_alphanumeric) {
        return None;
    }
    let of = |n: usize| starts[n.min(starts.len() - 1)];
    let words = p
        .spots
        .iter()
        .enumerate()
        .filter_map(|(n, &(first, x0, x1))| {
            let (from, to) = (of(first), p.spots.get(n + 1).map_or(text.len(), |next| of(next.0)));
            let held = text.get(from..to)?;
            let at = from..from + held.trim_end().len();
            let line = p.lines.get(p.breaks.partition_point(|&b| b <= first))?;
            (!at.is_empty()).then(|| Spoken { at, area: [x0.min(x1), line.2 - 0.8 * p.size, x0.max(x1), line.2 + 0.24 * p.size] })
        })
        .collect();
    text.truncate(text.trim_end().len());
    spans.retain_mut(|s| {
        s.at.end = s.at.end.min(text.len());
        !s.at.is_empty()
    });
    Some((text, words, spans))
}

fn blocks(sheet: &Sheet, body: f64, fields: usize) -> Vec<Block> {
    let whole = [0.0, 0.0, sheet.size.0, sheet.size.1];
    let figure = |area: Area, text: String, words: Vec<Spoken>| Block { kind: Kind::Figure, align: Align::Left, area, text, words, spans: Vec::new() };
    // A page whose words nobody can read shows as it is, a form does, and one with many labels: a map, a plan or a drawing.
    let mut short: Vec<usize> = Vec::new();
    for piece in sheet.bands.iter().flat_map(|b| &b.columns).flat_map(|c| &c.pieces) {
        if let Piece::Para(p) = piece {
            short.push(p.text().trim().chars().count());
        }
    }
    short.sort_unstable();
    let labels = short.len() > 40 && short[short.len() / 2] < 12;
    if labels || fields > 2 || sheet.doubts.iter().any(|d| matches!(d.why, Why::Scan | Why::Lost)) {
        let all = said(sheet);
        let (text, words) = together(&all);
        return vec![figure(whole, text, words)];
    }
    let mut out: Vec<Block> = Vec::new();
    let mut notes = Vec::new();
    for column in sheet.bands.iter().flat_map(|b| &b.columns) {
        // On a cover the small words are not below anything.
        let (text, small) = match parted(&column.pieces) {
            (_, [Piece::Para(p), ..]) if p.size > 0.93 * body => (&column.pieces[..], &[][..]),
            both => both,
        };
        let before = out.len();
        flowing(sheet, body, text, &mut out);
        // The sentence of one column that ends in the next.
        if before > 0 && before < out.len() {
            let (one, next) = (&out[before - 1], &out[before]);
            if next.kind == Kind::Text && matches!(one.kind, Kind::Text | Kind::Item) && one.text.chars().count() > 40 && goes_on(&one.text, &next.text) {
                let next = out.remove(before);
                let one = &mut out[before - 1];
                one.text.push(' ');
                let from = one.text.len();
                one.text.push_str(&next.text);
                let moved = |at: Range<usize>| at.start + from..at.end + from;
                one.words.extend(next.words.into_iter().map(|w| Spoken { at: moved(w.at), ..w }));
                one.spans.extend(next.spans.into_iter().map(|s| Span { at: moved(s.at), ..s }));
            }
        }
        let from = notes.len();
        flowing(sheet, body, small, &mut notes);
        for note in notes[from..].iter_mut().filter(|n| n.kind != Kind::Figure) {
            note.kind = Kind::Note;
        }
    }
    out.append(&mut notes);
    // Pictures that lie beside the text or behind it: each goes before the first block that stands lower.
    for &i in &sheet.loose {
        let shown = &sheet.pictures[i];
        let area = shown.area;
        if shown.ground || (area[2] - area[0]) * (area[3] - area[1]) < 0.01 * whole[2] * whole[3] || within(&whole, &area) > 0.8 {
            continue;
        }
        // Words that stand on it go with it, or they would be read twice.
        out.retain(|b| within(&b.area, &area) < 0.9);
        let at = out.iter().position(|b| b.area[1] >= area[1] && b.area[0] < area[2] && area[0] < b.area[2]).unwrap_or(out.len());
        out.insert(at, figure(area, String::new(), Vec::new()));
    }
    if out.is_empty() && !sheet.pictures.is_empty() {
        out.push(figure(whole, String::new(), Vec::new()));
    }
    out
}

/// Texts as one, a line for each row.
fn together(all: &[Said]) -> (String, Vec<Spoken>) {
    let (mut text, mut words) = (String::new(), Vec::new());
    for one in all {
        if !text.is_empty() {
            text.push(match one.after {
                After::Break => '\n',
                After::Cell => '\t',
                After::Same => ' ',
            });
        }
        let from = text.len();
        text.push_str(&one.text);
        words.extend(one.words.iter().map(|w| Spoken { at: w.at.start + from..w.at.end + from, area: w.area }));
    }
    (text, words)
}

fn flowing(sheet: &Sheet, body: f64, all: &[Piece], out: &mut Vec<Block>) {
    for piece in all {
        match piece {
            Piece::Para(p) => {
                let Some((text, words, mut spans)) = plain(p, true) else { continue };
                let deep = standing(p, body);
                let kind = if deep > 0 {
                    // It stands out by itself.
                    spans.clear();
                    Kind::Heading(deep)
                } else if p.sign.is_some() {
                    Kind::Item
                } else {
                    Kind::Text
                };
                out.push(Block { kind, align: p.align, area: p.area(), text, words, spans });
            }
            Piece::Table(t) if t.data || t.ruled => {
                let mut held = Vec::new();
                table(t, &mut held);
                let (text, words) = together(&held);
                // Its lines are part of it.
                let [x0, y0, x1, y1] = words.iter().map(|w| w.area).fold(t.area(), joined);
                let area = [(x0 - 2.0).max(0.0), (y0 - 2.0).max(0.0), (x1 + 2.0).min(sheet.size.0), (y1 + 2.0).min(sheet.size.1)];
                out.push(Block { kind: Kind::Figure, align: Align::Left, area, text, words, spans: Vec::new() });
            }
            // It only puts things side by side.
            Piece::Table(t) => {
                let mut cells: Vec<_> = t.cells.iter().collect();
                cells.sort_by_key(|c| (c.row, c.column));
                for cell in cells {
                    flowing(sheet, body, &cell.pieces, out);
                }
            }
            Piece::Picture(i) => {
                let area = sheet.pictures[*i].area;
                out.push(Block { kind: Kind::Figure, align: Align::Left, area, text: String::new(), words: Vec::new(), spans: Vec::new() });
            }
        }
    }
}
