//! How large each picture shows: the page contents are followed for their matrices and nothing else.

use crate::doc::Doc;
use crate::object::{Dict, Id, Obj, Parser, Token};
use crate::qpdf::Decode;
use std::collections::HashMap;
use std::ops::Range;

pub(crate) type Matrix = [f64; 6];

pub(crate) fn times(a: Matrix, b: Matrix) -> Matrix {
    [
        a[0] * b[0] + a[1] * b[2],
        a[0] * b[1] + a[1] * b[3],
        a[2] * b[0] + a[3] * b[2],
        a[2] * b[1] + a[3] * b[3],
        a[4] * b[0] + a[5] * b[2] + b[4],
        a[4] * b[1] + a[5] * b[3] + b[5],
    ]
}

/// Where a picture shows largest.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct Place {
    pub page: u32,
    /// Its box in the page's own space: x0, y0, x1, y1 with y up.
    pub area: [f64; 4],
    /// Its sides in points; a turned picture's are not the box's.
    pub size: (f64, f64),
    /// From its own square, 1 by 1 with y up, to the page.
    pub matrix: [f64; 6],
    /// How many were drawn before it.
    pub order: u32,
}

/// Where each picture shows largest, by object. A picture drawn in a way that is not followed (a pattern, a font's
/// letter) is not in it.
#[must_use]
pub fn places(doc: &Doc) -> HashMap<Id, Place> {
    places_on(doc, 0..doc.pages().len())
}

/// The same for some of the pages.
#[must_use]
pub fn places_on(doc: &Doc, pages: Range<usize>) -> HashMap<Id, Place> {
    let mut walk = Walk { doc, page: 0, drawn: 0, out: HashMap::new(), forms: HashMap::new(), left: 2_000_000 };
    for (index, page) in (0u32..).zip(doc.pages().iter()).skip(pages.start).take(pages.len()) {
        walk.page = index;
        let object = doc.get(page.id);
        let Some(dict) = object.dict() else { continue };
        let resources = inherited(doc, dict, "Resources");
        walk.contents(&contents(doc, dict), &resources, [1.0, 0.0, 0.0, 1.0, 0.0, 0.0], 0);
        for mark in doc.at(dict, "Annots").array().unwrap_or_default() {
            let mark = doc.resolve(mark);
            let Some(mark) = mark.dict() else { continue };
            if let Some(id) = doc.dict_at(mark, "AP").get("N").and_then(Obj::id) {
                walk.form(id, [1.0, 0.0, 0.0, 1.0, 0.0, 0.0], &resources, 0);
            }
        }
    }
    walk.out
}

/// A value a page can have from the tree above it.
#[must_use]
pub fn inherited(doc: &Doc, page: &Dict, key: &str) -> Dict {
    let mut node = page.clone();
    for _ in 0..64 {
        if let Some(d) = doc.at(&node, key).dict() {
            return d.clone();
        }
        match doc.at(&node, "Parent") {
            Obj::Dict(up) => node = up,
            _ => break,
        }
    }
    Dict::new()
}

/// The operators of a page, its parts joined.
#[must_use]
pub fn contents(doc: &Doc, page: &Dict) -> Vec<u8> {
    let parts: Vec<Id> = match page.get("Contents") {
        Some(Obj::Ref(id)) => match doc.get(*id) {
            Obj::Array(items) => items.iter().filter_map(Obj::id).collect(),
            _ => vec![*id],
        },
        Some(Obj::Array(items)) => items.iter().filter_map(Obj::id).collect(),
        _ => Vec::new(),
    };
    let mut out = Vec::new();
    for id in parts {
        out.extend(doc.data(id, Decode::General).unwrap_or_default());
        out.push(b'\n');
    }
    out
}

struct Walk<'a> {
    doc: &'a Doc,
    page: u32,
    drawn: u32,
    out: HashMap<Id, Place>,
    forms: HashMap<Id, Vec<u8>>,
    /// Operators still to follow: a hostile file can nest forms without end.
    left: usize,
}

impl Walk<'_> {
    fn contents(&mut self, data: &[u8], resources: &Dict, mut now: Matrix, depth: usize) {
        let objects = self.doc.dict_at(resources, "XObject");
        let mut parser = Parser::new(data);
        let mut held: Vec<Obj> = Vec::new();
        let mut kept: Vec<Matrix> = Vec::new();
        while let Some(token) = parser.token() {
            let op = match token {
                Token::Value(v) => {
                    held.push(v);
                    continue;
                }
                Token::Op(op) => op,
            };
            if self.left == 0 {
                return;
            }
            self.left -= 1;
            match op.as_slice() {
                b"q" => kept.push(now),
                b"Q" => now = kept.pop().unwrap_or(now),
                b"cm" => {
                    let n: Vec<f64> = held.iter().filter_map(Obj::number).collect();
                    if let Ok(m) = Matrix::try_from(n) {
                        now = times(m, now);
                    }
                }
                b"Do" => {
                    let id = held.last().and_then(Obj::name).and_then(|n| objects.get(&String::from_utf8_lossy(n))).and_then(Obj::id);
                    if let Some(id) = id {
                        self.drawn(id, now, resources, depth);
                    }
                }
                b"ID" => {
                    // A picture inside the contents: over its bytes to the end mark.
                    let from = parser.at();
                    let end = data[from..].windows(4).position(|w| {
                        w[0].is_ascii_whitespace() && &w[1..3] == b"EI" && !w[3].is_ascii_alphanumeric()
                    });
                    parser.seek(end.map_or(data.len(), |e| from + e + 3));
                }
                _ => {}
            }
            held.clear();
        }
    }

    fn drawn(&mut self, id: Id, now: Matrix, resources: &Dict, depth: usize) {
        let object = self.doc.get(id);
        let Some(dict) = object.dict() else { return };
        if dict.is("Subtype", "Image") {
            let (w, h) = (now[0].hypot(now[1]), now[2].hypot(now[3]));
            let corners = [(0.0, 0.0), (1.0, 0.0), (0.0, 1.0), (1.0, 1.0)]
                .map(|(x, y): (f64, f64)| (now[0] * x + now[2] * y + now[4], now[1] * x + now[3] * y + now[5]));
            let side = |f: fn(f64, f64) -> f64, of: fn(&(f64, f64)) -> f64, from: f64| corners.iter().map(of).fold(from, f);
            let area = [
                side(f64::min, |c| c.0, f64::MAX), side(f64::min, |c| c.1, f64::MAX),
                side(f64::max, |c| c.0, f64::MIN), side(f64::max, |c| c.1, f64::MIN),
            ];
            let place = Place { page: self.page, area, size: (w, h), matrix: now, order: self.drawn };
            self.drawn += 1;
            let known = self.out.entry(id).or_insert(place);
            if w * h > known.size.0 * known.size.1 {
                *known = place;
            }
        } else if dict.is("Subtype", "Form") {
            self.form(id, now, resources, depth + 1);
        }
    }

    fn form(&mut self, id: Id, now: Matrix, above: &Dict, depth: usize) {
        if depth > 12 {
            return;
        }
        let object = self.doc.get(id);
        let Some(dict) = object.dict() else { return };
        let own = Matrix::try_from(self.doc.numbers_at(dict, "Matrix")).unwrap_or([1.0, 0.0, 0.0, 1.0, 0.0, 0.0]);
        let resources = if dict.has("Resources") { self.doc.dict_at(dict, "Resources") } else { above.clone() };
        let data = self.forms.entry(id).or_insert_with(|| self.doc.data(id, Decode::General).unwrap_or_default()).clone();
        self.contents(&data, &resources, times(own, now), depth);
    }
}
