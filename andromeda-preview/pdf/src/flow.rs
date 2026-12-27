//! What a page says, in the order it is read, with the place of each word: for reading it aloud. The head and foot that
//! the pages share, and their numbers, are left out.

use crate::doc::Doc;
use crate::office::flat::flat;
use crate::office::heads::{Heads, glance, heads};
use crate::office::page::{Area, Para, Piece, Sheet, read};
use crate::office::table::Table;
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

/// The pages of a document as they are read, one after the other.
#[derive(Default)]
pub struct Flow {
    /// What these pages share at their tops and feet.
    known: Option<(Range<usize>, Vec<Heads>)>,
}

impl Flow {
    /// What page `index` says. Nothing for one that is not there or is only a picture.
    pub fn page(&mut self, doc: &Doc, index: usize) -> Vec<Said> {
        let pages = doc.pages();
        if index >= pages.len() {
            return Vec::new();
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
        let Some((range, heads)) = &self.known else { return Vec::new() };
        let none = Heads::default();
        let heads = heads.get(index - range.start).unwrap_or(&none);
        // What was filled in is read with the rest.
        let filled = flat(doc, &[index]).ok().flatten();
        let doc = filled.as_ref().unwrap_or(doc);
        let Some(page) = doc.pages().get(index).copied() else { return Vec::new() };
        said(&read(doc, &page, heads).0)
    }
}

fn said(sheet: &Sheet) -> Vec<Said> {
    let mut out: Vec<Said> = Vec::new();
    let mut notes = Vec::new();
    for column in sheet.bands.iter().flat_map(|b| &b.columns) {
        // Small print at the foot of a column would stand in the middle of a sentence.
        let size = |p: &Piece| if let Piece::Para(p) = p { Some(p.size) } else { None };
        let mut sizes: Vec<f64> = column.pieces.iter().filter_map(|p| if let Piece::Para(p) = p { Some(vec![p.size; p.lines.len()]) } else { None }).flatten().collect();
        sizes.sort_by(f64::total_cmp);
        let usual = sizes.get(sizes.len() / 2).copied().unwrap_or(0.0);
        let small = column.pieces.iter().rev().take_while(|p| size(p).is_some_and(|s| s < 0.93 * usual)).count();
        let (text, small) = column.pieces.split_at(column.pieces.len() - small);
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
    let mut text = String::new();
    // A number is said, a bullet is not.
    if let Some((sign, _)) = &p.sign {
        let sign: String = sign.iter().map(|r| r.text.as_str()).collect();
        if sign.chars().any(char::is_alphanumeric) {
            text = sign.trim().to_owned() + " ";
        }
    }
    let mut starts = Vec::new();
    let mut dots = 0;
    for c in p.runs.iter().flat_map(|r| r.text.chars()) {
        starts.push(text.len());
        dots = if c == '.' || c == '…' { dots + 1 } else { 0 };
        match c {
            '\u{ad}' => {}
            '\t' | '\n' | '\u{a0}' => text.push(' '),
            '.' if dots > 3 => {}
            c if c.is_control() || ('\u{e000}'..='\u{f8ff}').contains(&c) || c == '\u{fffd}' => {}
            c => text.push(c),
        }
    }
    starts.push(text.len());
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
    Some(Said { after, text: text.trim_end().to_owned(), words })
}
