//! What is filled in, typed or stamped on a page lies over it as a thing of its own. For another kind of file it has to
//! be words and shapes of the page like all others.

use crate::Error;
use crate::doc::{Doc, packed};
use crate::object::{Dict, Id, Obj};
use crate::placed::{Matrix, contents, inherited, times};

/// Marks that belong into the text, by their kind: not those that only a screen shows.
const KINDS: [&[u8]; 9] = [b"Widget", b"FreeText", b"Stamp", b"Highlight", b"Underline", b"StrikeOut", b"Ink", b"Square", b"Line"];
/// A button to press says nothing on paper.
const PUSH: i64 = 1 << 16;

/// How a mark looks now: its form.
fn look(doc: &Doc, mark: &Dict) -> Option<Id> {
    let looks = doc.dict_at(mark, "AP");
    let normal = looks.get("N")?;
    let object = doc.resolve(normal);
    match object {
        Obj::Stream(_) => normal.id(),
        Obj::Dict(states) => {
            let state = doc.at(mark, "AS").name().map(|n| String::from_utf8_lossy(n).into_owned())?;
            states.get(&state).and_then(Obj::id)
        }
        _ => None,
    }
}

/// Where a form goes that is to fill `rect`.
fn fit(doc: &Doc, form: Id, rect: &[f64]) -> Option<Matrix> {
    let object = doc.get(form);
    let d = object.dict()?;
    let area = <[f64; 4]>::try_from(doc.numbers_at(d, "BBox")).ok()?;
    let own = Matrix::try_from(doc.numbers_at(d, "Matrix")).unwrap_or([1.0, 0.0, 0.0, 1.0, 0.0, 0.0]);
    let b = crate::edit::trace::boxed(own, area);
    let (x0, y0, x1, y1) = (rect[0].min(rect[2]), rect[1].min(rect[3]), rect[0].max(rect[2]), rect[1].max(rect[3]));
    let (w, h) = (b[2] - b[0], b[3] - b[1]);
    if w <= 0.0 || h <= 0.0 {
        return None;
    }
    let (sx, sy) = ((x1 - x0) / w, (y1 - y0) / h);
    let m = [sx, 0.0, 0.0, sy, x0 - b[0] * sx, y0 - b[1] * sy];
    m.iter().all(|v| v.is_finite()).then_some(m)
}

/// How many quarter turns, clockwise, most letters of a page need to stand upright.
fn leaning(doc: &Doc, page: &crate::doc::Page) -> i64 {
    let trace = crate::edit::trace::trace(doc, page);
    let mut count = [0_usize; 4];
    for g in &trace.glyphs {
        let (a, b) = (page.to_shown(0.0, 0.0), page.to_shown(g.m[0], g.m[1]));
        let (x, y) = (b.0 - a.0, b.1 - a.1);
        let turn = if x.abs() > 10.0 * y.abs() { if x > 0.0 { 0 } else { 2 } } else if y.abs() > 10.0 * x.abs() { if y > 0.0 { 3 } else { 1 } } else { continue };
        count[turn] += 1;
    }
    let all: usize = count.iter().sum();
    (1..4).find(|&t| count[t] * 4 > all * 3 && all > 20).map_or(0, |t| i64::try_from(t).unwrap_or(0))
}

/// A copy of the document whose marks are parts of the pages; none when there are none to put there.
///
/// # Errors
/// What libqpdf says of a file that cannot be read again.
pub fn flat(doc: &Doc, which: &[usize]) -> Result<Option<Doc>, Error> {
    let pages = doc.pages();
    let mut out: Option<Doc> = None;
    for page in which.iter().filter_map(|&i| pages.get(i)) {
        let object = doc.get(page.id);
        let Some(dict) = object.dict() else { continue };
        let marks = doc.at(dict, "Annots");
        let mut left = Vec::new();
        let mut put: Vec<(Id, Matrix)> = Vec::new();
        for mark in marks.array().unwrap_or_default() {
            let held = doc.resolve(mark);
            let Some(d) = held.dict() else { continue };
            let hidden = doc.at(d, "F").int().unwrap_or(0) & (2 | 32) != 0;
            let push = {
                let above = doc.dict_at(d, "Parent");
                let of = |key: &str| if d.has(key) { doc.at(d, key) } else { doc.at(&above, key) };
                of("FT").name() == Some(b"Btn") && of("Ff").int().unwrap_or(0) & PUSH != 0
            };
            let kind = doc.at(d, "Subtype");
            if hidden || !kind.name().is_some_and(|k| KINDS.contains(&k)) {
                left.push(mark.clone());
                continue;
            }
            let rect = doc.numbers_at(d, "Rect");
            if !push && rect.len() == 4 && let Some(form) = look(doc, d) && let Some(m) = fit(doc, form, &rect) {
                put.push((form, m));
            } else if !push {
                left.push(mark.clone());
            }
        }
        let turn = leaning(doc, page);
        if turn == 0 && put.is_empty() && left.len() == marks.array().map_or(0, <[Obj]>::len) {
            continue;
        }
        if out.is_none() {
            out = Some(Doc::open(doc.current().as_ref().to_vec(), b"")?);
        }
        let Some(copy) = &mut out else { continue };
        if turn != 0 {
            let turns = i64::from(page.turns) + turn;
            copy.change(page.id, |d| d.set("Rotate", turns.rem_euclid(4) * 90));
        }
        if put.is_empty() && left.len() == marks.array().map_or(0, <[Obj]>::len) {
            copy.commit(Vec::new());
            continue;
        }
        let mut resources = inherited(doc, dict, "Resources");
        let mut objects = doc.dict_at(&resources, "XObject");
        let mut data = b"q\n".to_vec();
        data.extend(contents(doc, dict));
        data.extend_from_slice(b"\nQ\n");
        for (n, (form, m)) in put.iter().enumerate() {
            let name = format!("AndromedaFlat{n}");
            objects.set(&name, Obj::Ref(*form));
            // Forms go by the number they had: the copy holds the same objects.
            let m = times(*m, [1.0, 0.0, 0.0, 1.0, 0.0, 0.0]);
            data.extend_from_slice(format!("q {:.5} {:.5} {:.5} {:.5} {:.4} {:.4} cm /{name} Do Q\n", m[0], m[1], m[2], m[3], m[4], m[5]).as_bytes());
        }
        resources.set("XObject", objects);
        // A form's words may stand unsaid as marks of the screen; as an object to draw it needs its kind.
        for (form, _) in &put {
            copy.change(*form, |d| d.set("Subtype", Obj::Name(b"Form".to_vec())));
        }
        let new = copy.add(packed(Dict::new(), data));
        copy.change(page.id, |d| {
            d.set("Contents", Obj::Ref(new));
            d.set("Resources", resources);
            d.set("Annots", Obj::Array(left));
        });
        copy.commit(Vec::new());
    }
    Ok(out)
}
