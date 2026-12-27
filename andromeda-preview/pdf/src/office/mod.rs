//! A PDF as a Word file or an Excel one. [`page`] reads what a page is made of (paragraphs, columns, tables, pictures)
//! from the letters and shapes that [`crate::edit`] finds, [`heads`] what the pages share at their tops and feet, and
//! [`docx`] writes it down.

pub mod columns;
pub mod docx;
pub mod face;
pub mod figures;
pub mod fit;
pub mod flat;
pub mod grid;
pub mod heading;
pub mod heads;
pub mod lists;
pub mod page;
pub mod picture;
pub mod script;
pub mod shape;
pub mod table;
mod widths;
pub mod xlsx;
pub mod xml;
pub mod zip;

use crate::Error;
use crate::doc::Doc;
use crate::edit::write::{Changes, write};
use crate::qpdf::Write;
use page::{Area, Look, Para, Piece, Sheet, Why};
use std::collections::HashMap;

/// A part of a page as pixels: blue, green, red and one unused byte each, on white.
pub struct Painted {
    pub width: usize,
    pub height: usize,
    pub pixels: Vec<u8>,
}

/// Draws pages: this engine reads and writes files, and leaves the drawing to others.
pub trait Painter {
    /// Takes the file that the next pages are of.
    fn open(&mut self, bytes: Vec<u8>) -> bool;
    /// `area` of a page, in points from its top left, `scale` pixels to a point.
    fn paint(&mut self, page: usize, area: Area, scale: f64) -> Option<Painted>;
}

/// The pages as they were read, and the file without the words that went into the text.
pub struct Read {
    /// How most of the text looks.
    pub usual: Look,
    pub sheets: Vec<Sheet>,
    /// Which pages of the document they are.
    pub pages: Vec<usize>,
    /// A file to paint the pictures from; none when there are none.
    pub rest: Option<Vec<u8>>,
    /// The document with what was filled in as parts of its pages, where that is another one.
    pub flat: Option<Doc>,
}

impl Read {
    /// The places to look at: one for each reason on a page, and one for all the pages in a row that are only pictures.
    #[must_use]
    pub fn places(&self) -> Vec<Place> {
        let mut places: Vec<Place> = Vec::new();
        for (sheet, &page) in self.sheets.iter().zip(&self.pages) {
            for d in &sheet.doubts {
                if let Some(same) = places.iter_mut().rev().take_while(|p| p.last == page).find(|p| p.why == d.why) {
                    same.area = page::joined(same.area, d.area);
                } else if let Some(before) = places.last_mut().filter(|p| d.why == Why::Scan && p.why == d.why && p.last + 1 == page) {
                    before.last = page;
                } else {
                    places.push(Place { why: d.why, page, last: page, area: d.area });
                }
            }
        }
        places
    }
}

/// A place that may not be as it was in the document.
#[derive(Clone, Copy, Debug)]
pub struct Place {
    pub why: Why,
    pub page: usize,
    /// The last of the pages in a row that it stands for.
    pub last: usize,
    /// On the first of them, in points from its top left.
    pub area: Area,
}

/// Reads pages of a document. `going` hears how far it is, from 0 to 1, and says whether to go on.
///
/// # Errors
/// What libqpdf says of a file that cannot be read; none when `going` said no.
pub fn read(doc: &Doc, which: &[usize], going: &mut dyn FnMut(f64) -> bool) -> Result<Option<Read>, Error> {
    let flat = flat::flat(doc, which)?;
    let doc = flat.as_ref().unwrap_or(doc);
    let pages = doc.pages();
    let which: Vec<usize> = which.iter().copied().filter(|&i| i < pages.len()).collect();
    #[allow(clippy::cast_precision_loss)]
    let far = |n: usize, from: f64| from + 0.5 * n as f64 / which.len().max(1) as f64;
    let mut glances = Vec::with_capacity(which.len());
    for (n, &i) in which.iter().enumerate() {
        if !going(far(n, 0.0)) {
            return Ok(None);
        }
        glances.push(heads::glance(doc, &pages[i]));
    }
    let mut heads = heads::heads(&glances);
    heads.resize(which.len(), heads::Heads::default());
    let mut sheets = Vec::with_capacity(which.len());
    let mut rest: Option<Doc> = None;
    for (n, &i) in which.iter().enumerate() {
        if !going(far(n, 0.5)) {
            return Ok(None);
        }
        let (sheet, trace) = page::read(doc, &pages[i], &heads[n]);
        if sheet.pictures.iter().any(|p| p.source.is_none() || p.ground) {
            if rest.is_none() {
                rest = Some(Doc::open(doc.current().as_ref().to_vec(), b"")?);
            }
            if let Some(rest) = &mut rest {
                let gone = Changes { gone: sheet.taken.clone(), ..Changes::default() };
                if write(rest, &trace, &gone).is_err() {
                    rest.rollback();
                } else {
                    rest.commit(Vec::new());
                }
            }
        }
        sheets.push(sheet);
    }
    let usual = usual(&sheets);
    heading::headings(&mut sheets, &usual);
    heads::count(&mut sheets);
    let rest = rest.map(|r| r.save(&Write::default())).transpose()?;
    Ok(Some(Read { usual, sheets, pages: which, rest, flat }))
}

/// How most letters look.
fn usual(sheets: &[Sheet]) -> Look {
    fn each<'a>(pieces: &'a [Piece], f: &mut dyn FnMut(&'a Para)) {
        for p in pieces {
            match p {
                Piece::Para(p) => f(p),
                Piece::Table(t) => t.cells.iter().for_each(|c| each(&c.pieces, f)),
                Piece::Picture(_) => {}
            }
        }
    }
    let mut count: HashMap<(String, i64, u32), usize> = HashMap::new();
    #[allow(clippy::cast_possible_truncation)]
    for sheet in sheets {
        for c in sheet.bands.iter().flat_map(|b| &b.columns) {
            each(&c.pieces, &mut |p| {
                for r in &p.runs {
                    *count.entry((r.look.family.clone(), (r.look.size * 2.0).round() as i64, r.look.rgb)).or_default() += r.text.len();
                }
            });
        }
    }
    let most = count.into_iter().max_by(|a, b| a.1.cmp(&b.1).then_with(|| b.0.cmp(&a.0)));
    #[allow(clippy::cast_precision_loss)]
    let (family, size, rgb) = most.map_or_else(|| ("Arial".into(), 11.0, 0), |((f, s, c), _)| (f, s as f64 / 2.0, c));
    Look { family, size, rgb, ..Look::default() }
}
