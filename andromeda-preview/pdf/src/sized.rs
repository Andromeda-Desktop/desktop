//! Pages of one size: what a page shows is made to fit a sheet, in the middle and never stretched, and everything that
//! is measured on the page goes along: marks, fields, links and the places that chapters and links lead to.

use crate::doc::{Doc, Page};
use crate::marks::settle_list;
use crate::object::{Dict, Id, Obj, Parser, Token, numbers};
use crate::pages::on_its_own;
use crate::placed::contents;
use crate::stamp;
use std::collections::HashMap;

/// Closer than this, in points, two sizes are one.
const SAME: f64 = 1.0;

/// How a page's own space moves: grown by `by`, then along by `x` and `y`.
#[derive(Clone, Copy, Debug)]
struct Move {
    by: f64,
    x: f64,
    y: f64,
}

impl Move {
    fn across(self, x: f64) -> f64 {
        x * self.by + self.x
    }
    fn up(self, y: f64) -> f64 {
        y * self.by + self.y
    }
    /// x and y in turn.
    fn points(self, all: &[f64]) -> Obj {
        numbers(&all.iter().enumerate().map(|(i, v)| if i % 2 == 0 { self.across(*v) } else { self.up(*v) }).collect::<Vec<_>>())
    }
    fn lengths(self, all: &[f64]) -> Obj {
        numbers(&all.iter().map(|v| v * self.by).collect::<Vec<_>>())
    }
}

/// The size a page of `now` gets on a sheet of `sheet`, whose sides may come in any order: a wide page stays wide.
#[must_use]
pub fn turned(now: (f64, f64), sheet: (f64, f64)) -> (f64, f64) {
    let (short, long) = (sheet.0.min(sheet.1), sheet.0.max(sheet.1));
    if now.0 > now.1 { (long, short) } else { (short, long) }
}

/// Whether the page has another size than it would get.
#[must_use]
pub fn differs(now: (f64, f64), sheet: (f64, f64)) -> bool {
    let to = turned(now, sheet);
    (now.0 - to.0).abs() > SAME || (now.1 - to.1).abs() > SAME
}

/// Puts pages on sheets of one size, in points. A page that is smaller grows only with `grow`; one that is larger always
/// shrinks. False when nothing had to change or a page is not there.
pub fn resize(doc: &mut Doc, which: &[usize], sheet: (f64, f64), grow: bool) -> bool {
    let pages = doc.pages();
    if which.iter().any(|&i| i >= pages.len()) || ![sheet.0, sheet.1].iter().all(|v| (72.0..=14_400.0).contains(v)) {
        return false;
    }
    let mut moved: HashMap<Id, Move> = HashMap::new();
    let mut touched = Vec::new();
    for &i in which {
        let page = pages[i];
        if !differs(page.size(), sheet) || moved.contains_key(&page.id) {
            continue;
        }
        let to = turned(page.size(), sheet);
        moved.insert(page.id, resize_one(doc, &page, if page.turns % 2 == 1 { (to.1, to.0) } else { to }, grow));
        touched.extend(u32::try_from(i));
    }
    if moved.is_empty() {
        return false;
    }
    places(doc, &moved);
    let order: Vec<Id> = pages.iter().map(|p| p.id).collect();
    stamp::renumber(doc, &order); // at the edges of the sheets they are on now
    doc.commit(touched)
}

/// `to` in the page's own space.
fn resize_one(doc: &mut Doc, page: &Page, to: (f64, f64), grow: bool) -> Move {
    let [x0, y0, x1, y1] = page.area;
    let (w, h) = (x1 - x0, y1 - y0);
    let fits = (to.0 / w).min(to.1 / h);
    let by = if grow { fits } else { fits.min(1.0) };
    let m = Move { by, x: (to.0 - by * w) / 2.0 - by * x0, y: (to.1 - by * h) / 2.0 - by * y0 };

    settle_list(doc, page.id);
    let mut dict = on_its_own(doc, page.id);
    let (own, ours) = stamp::own_parts(doc, page.id);
    if !own.is_empty() {
        // What the page leaves open or closes too often stays inside.
        let (least, open) = balance(&contents(doc, &dict));
        let mut before = Vec::new();
        before.extend_from_slice(b"q ");
        for v in [m.by, 0.0, 0.0, m.by, m.x, m.y] {
            crate::object::write_real(v, &mut before);
            before.push(b' ');
        }
        before.extend_from_slice(b"cm ");
        // What was cut off, or hung over the edge, does not show up in the new room round the page.
        for v in [x0, y0, w, h] {
            crate::object::write_real(v, &mut before);
            before.push(b' ');
        }
        before.extend_from_slice(b"re W n ");
        before.extend(b"q ".repeat(least));
        before.push(b'\n');
        let mut after = b"\n".to_vec();
        after.extend(b"Q ".repeat(open + 1));
        after.push(b'\n');
        let mut parts = vec![Obj::Ref(doc.add_stream(Dict::new(), before))];
        parts.extend(own);
        parts.push(Obj::Ref(doc.add_stream(Dict::new(), after)));
        parts.extend(ours);
        dict.set("Contents", parts);
        patterns(doc, &mut dict, m);
    }
    for key in ["BleedBox", "TrimBox", "ArtBox"] {
        let was = doc.numbers_at(&dict, key);
        if was.len() == 4 {
            dict.set(key, m.points(&was));
        }
    }
    let whole = numbers(&[0.0, 0.0, to.0, to.1]);
    dict.set("MediaBox", whole.clone());
    dict.set("CropBox", whole);
    for key in ["UserUnit", "Thumb", "VP"] {
        dict.remove(key);
    }
    for id in doc.at(&dict, "Annots").array().unwrap_or_default().iter().filter_map(Obj::id) {
        annotation(doc, id, m);
    }
    doc.set(page.id, dict);
    m
}

/// How many states a page's contents need open to close no more than there are, and how many are open after them then.
fn balance(data: &[u8]) -> (usize, usize) {
    let (mut now, mut least) = (0_i64, 0_i64);
    let mut parser = Parser::new(data);
    while let Some(token) = parser.token() {
        let Token::Op(op) = token else { continue };
        match op.as_slice() {
            b"q" => now += 1,
            b"Q" => {
                now -= 1;
                least = least.min(now);
            }
            b"ID" => crate::pages::past_picture(&mut parser, data),
            _ => {}
        }
    }
    (usize::try_from(-least).unwrap_or(0), usize::try_from(now - least).unwrap_or(0))
}

/// A pattern is measured from the page and not from where it is drawn.
fn patterns(doc: &mut Doc, page: &mut Dict, m: Move) {
    let mut resources = doc.dict_at(page, "Resources");
    let mut all = doc.dict_at(&resources, "Pattern");
    if all.0.is_empty() {
        return;
    }
    for (_, value) in &mut all.0 {
        let from = value.id();
        let mut pattern = doc.resolve(value);
        if let Obj::Stream(s) = &mut pattern
            && s.data.is_none()
            && let Some(id) = from
        {
            s.data = doc.data(id, crate::qpdf::Decode::None).map(std::sync::Arc::new);
        }
        let Some(dict) = pattern.dict_mut() else { continue };
        let was = <[f64; 6]>::try_from(doc.numbers_at(dict, "Matrix")).unwrap_or([1.0, 0.0, 0.0, 1.0, 0.0, 0.0]);
        dict.set("Matrix", numbers(&[was[0] * m.by, was[1] * m.by, was[2] * m.by, was[3] * m.by, m.across(was[4]), m.up(was[5])]));
        *value = Obj::Ref(doc.add(pattern));
    }
    resources.set("Pattern", all);
    page.set("Resources", resources);
}

fn annotation(doc: &mut Doc, id: Id, m: Move) {
    let mut object = doc.get(id);
    let Some(dict) = object.dict_mut() else { return };
    for key in ["Rect", "QuadPoints", "L", "Vertices", "CL"] {
        let was = doc.numbers_at(dict, key);
        if !was.is_empty() {
            dict.set(key, m.points(&was));
        }
    }
    let ink = doc.at(dict, "InkList");
    if let Some(strokes) = ink.array() {
        let strokes: Vec<Obj> = strokes
            .iter()
            .map(|s| m.points(&doc.resolve(s).array().unwrap_or_default().iter().filter_map(|v| doc.resolve(v).number()).collect::<Vec<_>>()))
            .collect();
        dict.set("InkList", strokes);
    }
    let edge = doc.numbers_at(dict, "RD");
    if !edge.is_empty() {
        dict.set("RD", m.lengths(&edge));
    }
    let mut style = doc.dict_at(dict, "BS");
    if let Some(wide) = doc.at(&style, "W").number() {
        style.set("W", wide * m.by);
        dict.set("BS", style);
    }
    let border = doc.numbers_at(dict, "Border");
    if border.len() >= 3 {
        dict.set("Border", m.lengths(&border[..3]));
    } else if dict.is("Subtype", "Link") && !dict.has("BS") {
        dict.set("Border", m.lengths(&[0.0, 0.0, 1.0])); // what it has when it says nothing
    }
    // Letters typed into a field later are as large as the ones beside it.
    let every = || Some(doc.at(&doc.dict_at(&doc.root(), "AcroForm"), "DA")).filter(|_| dict.is("Subtype", "Widget"));
    if let Some(look) = inherited(doc, dict, "DA").or_else(every).and_then(|v| v.string().map(<[u8]>::to_vec)) {
        dict.set("DA", Obj::Str(letters(&look, m.by)));
    }
    doc.set(id, object);
}

/// What a field, or one of those it is part of, says.
fn inherited(doc: &Doc, dict: &Dict, key: &str) -> Option<Obj> {
    let mut at = dict.clone();
    for _ in 0..32 {
        let own = doc.at(&at, key);
        if !own.is_null() {
            return Some(own);
        }
        at = doc.at(&at, "Parent").dict()?.clone();
    }
    None
}

/// The same look with the size of its letters changed; 0 is a size that fits by itself and stays.
fn letters(look: &[u8], by: f64) -> Vec<u8> {
    let mut out = Vec::new();
    let mut parser = Parser::new(look);
    let mut waiting: Vec<Obj> = Vec::new();
    while let Some(token) = parser.token() {
        match token {
            Token::Value(v) => waiting.push(v),
            Token::Op(op) => {
                if op == b"Tf"
                    && let Some(size) = waiting.last_mut()
                    && let Some(was) = size.number()
                {
                    *size = Obj::Real(was * by);
                }
                for v in waiting.drain(..) {
                    v.write(&mut out);
                    out.push(b' ');
                }
                out.extend_from_slice(&op);
                out.push(b' ');
            }
        }
    }
    out
}

/// Every place on a page that moved, wherever the file keeps it.
fn places(doc: &mut Doc, moved: &HashMap<Id, Move>) {
    for id in doc.ids() {
        let mut object = doc.get(id);
        if place(doc, &mut object, moved, 0) {
            doc.set(id, object);
        }
    }
}

fn place(doc: &Doc, object: &mut Obj, moved: &HashMap<Id, Move>, depth: usize) -> bool {
    if depth > 32 {
        return false;
    }
    let mut changed = false;
    match object {
        Obj::Array(all) => {
            if let [Obj::Ref(page), Obj::Name(kind), rest @ ..] = all.as_mut_slice()
                && let Some(m) = moved.get(page)
            {
                let ways: &[bool] = match kind.as_slice() {
                    b"XYZ" => &[true, false],
                    b"FitH" | b"FitBH" => &[false],
                    b"FitV" | b"FitBV" => &[true],
                    b"FitR" => &[true, false, true, false],
                    _ => &[],
                };
                for (value, across) in rest.iter_mut().zip(ways) {
                    if let Some(v) = doc.resolve(value).number() {
                        *value = Obj::Real(if *across { m.across(v) } else { m.up(v) });
                        changed = true;
                    }
                }
                return changed;
            }
            for value in all {
                changed |= place(doc, value, moved, depth + 1);
            }
        }
        Obj::Dict(dict) => {
            for (_, value) in &mut dict.0 {
                changed |= place(doc, value, moved, depth + 1);
            }
        }
        _ => {}
    }
    changed
}
