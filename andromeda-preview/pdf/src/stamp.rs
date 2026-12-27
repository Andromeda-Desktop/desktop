//! What goes on every page: page numbers, which follow their pages when those move, with words beside them, and a
//! watermark. Both are parts of the page of their own, so they change and go again without a trace.

use crate::doc::{Doc, Page, packed};
use crate::marks::style_of;
use crate::near::{Type, body};
use crate::object::{Dict, Id, Obj, numbers, write_real};
use crate::text::{Frame, Style, advance, draw, measure};
use std::collections::HashMap;

const NUMBERS: &str = "AndromedaNumbers";
const WATERMARK: &str = "AndromedaWatermark";
/// The part before the page's own that keeps its state from ours.
const APART: &str = "AndromedaApart";
/// Points between a number and the edges of the page.
const MARGIN: f64 = 28.0;
const MOST_DIGITS: u8 = 12;

/// One thing in one of the six places at the edge of a page.
#[derive(Clone, Debug, PartialEq)]
pub struct Line {
    /// 0 to 2: top left, middle and right; 3 to 5: the same at the bottom.
    pub place: u8,
    /// 0 is the page number, in whose text `{n}` is the number and `{all}` the last one: "{n} / {all}", "Page {n}". Any
    /// other says the same on every page, and what it means is up to who asked for it.
    pub kind: u8,
    /// Which way of writing it was picked, for who asked.
    pub how: u8,
    pub text: String,
}

/// What stands at the edges of the pages: their numbers, and words that are the same on all of them.
#[derive(Clone, Debug, PartialEq)]
pub struct Numbers {
    pub lines: Vec<Line>,
    /// The zero of the digits numbers are written with: '0', '०' and the like.
    pub zero: char,
    pub size: f64,
    /// The number of the first page that has one.
    pub first: i64,
    /// Numbers with fewer digits get zeros in front: 0007.
    pub least: u8,
    /// Every second page of the document is the back of a sheet: left and right change places there.
    pub sheets: bool,
}

#[derive(Clone, Debug, PartialEq)]
pub struct Watermark {
    pub text: String,
    /// 0xRRGGBB.
    pub rgb: u32,
    /// 0 to 1.
    pub strong: f64,
    /// From corner to corner, or level across the middle.
    pub slanted: bool,
}

/// Numbers these pages in place of any there; none are left without `new`. False when a page is not there or a letter
/// could not be drawn.
pub fn number(doc: &mut Doc, which: &[usize], new: Option<&Numbers>) -> bool {
    let pages = doc.pages();
    if which.iter().any(|&i| i >= pages.len()) {
        return false;
    }
    let had: Vec<usize> = (0..pages.len()).filter(|&i| part(doc, pages[i].id, NUMBERS).is_some()).collect();
    for &i in &had {
        take_off(doc, pages[i].id, NUMBERS);
    }
    let mut touched = had;
    if let Some(new) = new.filter(|n| !n.lines.is_empty()) {
        let mut on = which.to_vec();
        on.sort_unstable();
        on.dedup();
        let on: Vec<(usize, Page)> = on.iter().map(|&i| (i, pages[i])).collect();
        if write_numbers(doc, &on, new).is_err() {
            doc.rollback();
            return false;
        }
        touched.extend_from_slice(which);
    }
    finish(doc, touched)
}

fn finish(doc: &mut Doc, mut touched: Vec<usize>) -> bool {
    touched.sort_unstable();
    touched.dedup();
    doc.commit(touched.into_iter().filter_map(|i| u32::try_from(i).ok()).collect());
    true
}

/// The numbers the document has, as they were asked for.
#[must_use]
pub fn numbers_on(doc: &Doc) -> Option<Numbers> {
    doc.pages().iter().find_map(|p| part(doc, p.id, NUMBERS)).map(|how| asked(doc, &how))
}

fn asked(doc: &Doc, how: &Dict) -> Numbers {
    let small = |d: &Dict, key: &str, most: u8| doc.at(d, key).int().and_then(|v| u8::try_from(v).ok()).unwrap_or(0).min(most);
    let lines = doc.at(how, "Lines");
    let lines = lines.array().unwrap_or_default().iter().take(6).filter_map(|line| {
        let line = doc.resolve(line).dict()?.clone();
        Some(Line { place: small(&line, "Place", 5), kind: small(&line, "Kind", 255), how: small(&line, "How", 255), text: doc.text_at(&line, "Text")? })
    });
    Numbers {
        lines: lines.collect(),
        zero: doc.text_at(how, "Zero").and_then(|z| z.chars().next()).unwrap_or('0'),
        size: doc.at(how, "Size").number().unwrap_or(10.0),
        first: doc.at(how, "First").int().unwrap_or(1),
        least: small(how, "Least", MOST_DIGITS),
        sheets: matches!(doc.at(how, "Sheets"), Obj::Bool(true)),
    }
}

/// After pages moved: each says its number again. Part of the edit under way.
pub(crate) fn renumber(doc: &mut Doc, order: &[Id]) {
    let Some(how) = order.iter().find_map(|&id| part(doc, id, NUMBERS)) else { return };
    let how = asked(doc, &how);
    // The tree the pages stand in is new and not committed yet, so they are read by their objects.
    let numbered: Vec<(usize, Page)> = order
        .iter()
        .enumerate()
        .filter(|(_, id)| part(doc, **id, NUMBERS).is_some())
        .filter_map(|(i, &id)| Some((i, doc.page_of(id)?)))
        .collect();
    for (_, page) in &numbered {
        take_off(doc, page.id, NUMBERS);
    }
    let _ = write_numbers(doc, &numbered, &how);
}

/// Letters drawn once and used on every page.
struct Letters {
    style: Style,
    done: HashMap<String, (Id, f64)>,
    high: f64,
}

impl Letters {
    fn new(doc: &Doc, page: &Page, size: f64) -> Self {
        // As the page is written, a little paler than its words.
        let style = style_of(doc, &Type { size, rgb: 0x4d_4d_4d, bold: false, italic: false, ..body(doc, page) });
        Self { style, done: HashMap::new(), high: size * 1.6 }
    }

    fn get(&mut self, doc: &mut Doc, text: &str) -> Result<(Id, f64), String> {
        if let Some(&known) = self.done.get(text) {
            return Ok(known);
        }
        let w = advance(text, &self.style);
        let frame = Frame { width: w + 5.0, height: self.high, pad: 2.0, lines: false, cells: None, shrink: false };
        let shown = draw(doc, text, &self.style, &frame)?;
        let form = Dict::new()
            .with("Type", "XObject")
            .with("Subtype", "Form")
            .with("BBox", numbers(&[0.0, 0.0, frame.width, frame.height]))
            .with("Resources", shown.resources);
        let id = doc.add(packed(form, shown.content));
        self.done.insert(text.to_owned(), (id, w));
        Ok((id, w))
    }
}

fn digits(n: i64, how: &Numbers) -> String {
    let least = usize::from(how.least.min(MOST_DIGITS));
    format!("{n:0least$}").chars().map(|c| c.to_digit(10).and_then(|d| char::from_u32(u32::from(how.zero) + d)).unwrap_or(c)).collect()
}

/// What a line says on page `n` of up to `last`, in the parts it is drawn in: digits one by one, what is between them
/// whole, since its letters may join.
fn said(line: &Line, how: &Numbers, n: i64, last: i64) -> Vec<String> {
    if line.kind != 0 {
        return vec![line.text.clone()];
    }
    let mut parts: Vec<String> = Vec::new();
    let mut rest = line.text.as_str();
    while !rest.is_empty() {
        let next = ["{n}", "{all}"].iter().filter_map(|k| rest.find(k).map(|at| (at, *k))).min();
        let (at, key) = next.unwrap_or((rest.len(), ""));
        if at > 0 {
            parts.push(rest[..at].to_owned());
        }
        if !key.is_empty() {
            parts.extend(digits(if key == "{n}" { n } else { last }, how).chars().map(String::from));
        }
        rest = &rest[at + key.len()..];
    }
    parts
}

/// How much each of three lines beside one another has to shrink to stand apart, by their widths; 0 is none there.
fn fit(wide: [f64; 3], room: f64) -> [f64; 3] {
    const APART: f64 = 12.0;
    let least = |w: f64, room: f64| if w > room { room / w } else { 1.0 };
    let [left, middle, right] = wide;
    if middle == 0.0 {
        // The shorter one keeps its size where the longer one alone has to give way.
        if left == 0.0 || right == 0.0 || left + right + APART <= room {
            return wide.map(|w| least(w, room));
        }
        let half = (room - APART) / 2.0;
        let most = |other: f64| half.max(room - APART - other);
        return [least(left, most(right)), 1.0, least(right, most(left))];
    }
    let beside = left.max(right);
    if beside == 0.0 {
        return [1.0, least(middle, room), 1.0];
    }
    // The middle one stays in the middle, so both sides have what the longer of them needs.
    let most = (room - 2.0 * (beside + APART)).max(room / 3.0 - APART);
    let middle = least(middle, most);
    let side = (room - wide[1] * middle) / 2.0 - APART;
    [least(left, side), middle, least(right, side)]
}

fn write_numbers(doc: &mut Doc, pages: &[(usize, Page)], how: &Numbers) -> Result<(), String> {
    let Some((_, first)) = pages.first() else { return Ok(()) };
    let mut letters = Letters::new(doc, first, how.size.clamp(4.0, 72.0));
    let last = how.first + i64::try_from(pages.len()).unwrap_or(0) - 1;
    let state = Dict::new()
        .with(
            "Lines",
            Obj::Array(
                how.lines
                    .iter()
                    .map(|l| {
                        let line = Dict::new().with("Place", i64::from(l.place)).with("Kind", i64::from(l.kind)).with("How", i64::from(l.how));
                        Obj::Dict(line.with("Text", Obj::text(&l.text)))
                    })
                    .collect(),
            ),
        )
        .with("Zero", Obj::text(&how.zero.to_string()))
        .with("Size", Obj::Real(how.size))
        .with("First", how.first)
        .with("Least", i64::from(how.least))
        .with("Sheets", Obj::Bool(how.sheets));
    for (n, (at, page)) in (how.first..).zip(pages) {
        let (w, h) = page.size();
        let mut content = Vec::new();
        let mut used = Dict::new();
        for bottom in [false, true] {
            let mut row: [Vec<(Id, f64)>; 3] = Default::default();
            for line in how.lines.iter().filter(|l| (l.place >= 3) == bottom) {
                let mut side = usize::from(line.place % 3);
                if how.sheets && at % 2 == 1 {
                    side = 2 - side;
                }
                // The last one asked for has the place.
                row[side] = said(line, how, n, last).iter().map(|text| letters.get(doc, text)).collect::<Result<_, _>>()?;
            }
            let wide: [f64; 3] = std::array::from_fn(|i| row[i].iter().map(|p| p.1).sum());
            let scale = fit(wide, (w - 2.0 * MARGIN).max(1.0));
            let y = if bottom { MARGIN - letters.high * 0.25 } else { h - MARGIN - letters.high * 0.75 };
            for (side, parts) in row.iter().enumerate() {
                let k = scale[side];
                let mut x = match side {
                    0 => MARGIN,
                    1 => (w - wide[1] * k) / 2.0,
                    _ => w - MARGIN - wide[2] * k,
                };
                for (id, own) in parts {
                    let name = format!("L{}", id.0);
                    used.set(&name, Obj::Ref(*id));
                    content.extend_from_slice(b"q ");
                    // On one line with the others, also when it is smaller.
                    put(&mut content, &[k, 0.0, 0.0, k, x - 2.0 * k, y + letters.high * 0.35 * (1.0 - k)], "cm");
                    content.extend_from_slice(format!("/{name} Do Q\n").as_bytes());
                    x += own * k;
                }
            }
        }
        let look = Look { content, resources: Dict::new().with("XObject", used), width: w, height: h };
        put_on(doc, page, NUMBERS, state.clone(), look, [0.0, 0.0], 0.0);
    }
    Ok(())
}

/// Puts a watermark on these pages in place of any there; none is left without `new`.
pub fn watermark(doc: &mut Doc, which: &[usize], new: Option<&Watermark>) -> bool {
    let pages = doc.pages();
    if which.iter().any(|&i| i >= pages.len()) {
        return false;
    }
    let mut touched: Vec<usize> = (0..pages.len()).filter(|&i| part(doc, pages[i].id, WATERMARK).is_some()).collect();
    for &i in &touched {
        take_off(doc, pages[i].id, WATERMARK);
    }
    if let Some(new) = new.filter(|n| !n.text.trim().is_empty()) {
        if write_watermark(doc, &pages, which, new).is_err() {
            doc.rollback();
            return false;
        }
        touched.extend_from_slice(which);
    }
    finish(doc, touched)
}

#[must_use]
pub fn watermark_on(doc: &Doc) -> Option<Watermark> {
    let how = doc.pages().iter().find_map(|p| part(doc, p.id, WATERMARK))?;
    Some(Watermark {
        text: doc.text_at(&how, "Text")?,
        rgb: u32::try_from(doc.at(&how, "Color").int()?).ok()?,
        strong: doc.at(&how, "Strong").number()?,
        slanted: matches!(doc.at(&how, "Slanted"), Obj::Bool(true)),
    })
}

fn write_watermark(doc: &mut Doc, pages: &[Page], which: &[usize], how: &Watermark) -> Result<(), String> {
    const SIZE: f64 = 48.0;
    let style = style_of(doc, &Type { bold: true, size: SIZE, rgb: how.rgb, ..Type::default() });
    let text = how.text.trim();
    let (w, h) = measure(text, &style);
    let frame = Frame { width: w + 4.0, height: h + 8.0, pad: 2.0, lines: true, cells: None, shrink: false };
    let shown = draw(doc, text, &style, &frame)?;
    // As one group, so that letters that touch are not darker where they do.
    let form = Dict::new()
        .with("Type", "XObject")
        .with("Subtype", "Form")
        .with("BBox", numbers(&[0.0, 0.0, frame.width, frame.height]))
        .with("Group", Dict::new().with("S", "Transparency"))
        .with("Resources", shown.resources);
    let words = doc.add(packed(form, shown.content));
    let faint = doc.add(Dict::new().with("Type", "ExtGState").with("ca", Obj::Real(how.strong.clamp(0.02, 1.0))));
    for &i in which {
        let page = &pages[i];
        let (pw, ph) = page.size();
        let angle = if how.slanted { ph.atan2(pw) } else { 0.0 };
        // As large as it fits across, but no taller than a fifth of the page.
        let across = if how.slanted { pw.hypot(ph) * 0.72 } else { pw * 0.8 };
        let scale = (across / frame.width).min(ph.min(pw) * 0.35 / frame.height);
        let (w, h) = (frame.width * scale, frame.height * scale);
        let mut content = b"/Faint gs ".to_vec();
        put(&mut content, &[scale, 0.0, 0.0, scale, 0.0, 0.0], "cm");
        content.extend_from_slice(b"/Words Do\n");
        let resources = Dict::new()
            .with("XObject", Dict::new().with("Words", Obj::Ref(words)))
            .with("ExtGState", Dict::new().with("Faint", Obj::Ref(faint)));
        let asked = Dict::new()
            .with("Text", Obj::text(&how.text))
            .with("Color", i64::from(how.rgb))
            .with("Strong", Obj::Real(how.strong))
            .with("Slanted", Obj::Bool(how.slanted));
        let look = Look { content, resources, width: w, height: h };
        put_on(doc, page, WATERMARK, asked, look, [(pw - w) / 2.0, (ph - h) / 2.0], angle);
    }
    Ok(())
}

fn put(out: &mut Vec<u8>, values: &[f64], op: &str) {
    for v in values {
        write_real(*v, out);
        out.push(b' ');
    }
    out.extend_from_slice(op.as_bytes());
    out.push(b' ');
}

struct Look {
    content: Vec<u8>,
    resources: Dict,
    width: f64,
    height: f64,
}

/// Draws `look` with its upper left corner `at` this place of the page as it shows, turned round its middle.
fn put_on(doc: &mut Doc, page: &Page, name: &str, asked: Dict, look: Look, at: [f64; 2], angle: f64) {
    let (sin, cos) = angle.sin_cos();
    let (cx, cy) = (look.width / 2.0, look.height / 2.0);
    // Round its middle, then to its place on the page as it shows, then with the page's own turns.
    let (_, high) = page.size();
    let (x, y) = (at[0] + cx, high - at[1] - cy);
    let mut content = Vec::new();
    let (ox, oy) = page.to_page(0.0, high);
    let turned = match page.turns {
        1 => [0.0, 1.0, -1.0, 0.0, ox, oy],
        2 => [-1.0, 0.0, 0.0, -1.0, ox, oy],
        3 => [0.0, -1.0, 1.0, 0.0, ox, oy],
        _ => [1.0, 0.0, 0.0, 1.0, ox, oy],
    };
    put(&mut content, &turned, "cm");
    put(&mut content, &[cos, sin, -sin, cos, x, y], "cm");
    put(&mut content, &[1.0, 0.0, 0.0, 1.0, -cx, -cy], "cm");
    content.extend_from_slice(&look.content);
    let form = Dict::new()
        .with("Type", "XObject")
        .with("Subtype", "Form")
        .with("BBox", numbers(&[page.area[0], page.area[1], page.area[2], page.area[3]]))
        .with("Resources", look.resources);
    let form = doc.add(packed(form, content));
    let mark = doc.add_stream(Dict::new().with(name, asked), format!("\n/Artifact <</Type /Pagination>> BDC q /{name} Do Q EMC\n").into_bytes());
    let mut parts = parts(doc, page.id);
    if !parts.iter().any(|o| flagged(doc, o, APART).is_some()) {
        parts = set_apart(doc, parts);
    }
    parts.push(Obj::Ref(mark));
    let mut dict = crate::pages::on_its_own(doc, page.id);
    let mut resources = doc.dict_at(&dict, "Resources");
    let mut forms = doc.dict_at(&resources, "XObject");
    forms.set(name, Obj::Ref(form));
    resources.set("XObject", forms);
    dict.set("Resources", resources);
    dict.set("Contents", parts);
    doc.set(page.id, dict);
}

fn parts(doc: &Doc, page: Id) -> Vec<Obj> {
    let object = doc.get(page);
    let Some(own) = object.dict().and_then(|d| d.get("Contents")).cloned() else { return Vec::new() };
    match doc.resolve(&own) {
        Obj::Array(all) => all,
        Obj::Null => Vec::new(),
        _ => vec![own],
    }
}

fn set_apart(doc: &mut Doc, mut parts: Vec<Obj>) -> Vec<Obj> {
    let before = doc.add_stream(Dict::new().with(APART, Obj::Int(0)), b"q\n".to_vec());
    let after = doc.add_stream(Dict::new().with(APART, Obj::Int(1)), b"\nQ\n".to_vec());
    parts.insert(0, Obj::Ref(before));
    parts.push(Obj::Ref(after));
    parts
}

/// The parts of a page whose own are now `own`, with `ours` over it as before.
pub(crate) fn apart(doc: &mut Doc, own: Id, ours: &[Obj]) -> Vec<Obj> {
    let mut parts = set_apart(doc, vec![Obj::Ref(own)]);
    parts.extend_from_slice(ours);
    parts
}

/// What the page itself draws, and what of ours is drawn over it.
pub(crate) fn own_parts(doc: &Doc, page: Id) -> (Vec<Obj>, Vec<Obj>) {
    parts(doc, page)
        .into_iter()
        .filter(|p| flagged(doc, p, APART).is_none())
        .partition(|p| ![NUMBERS, WATERMARK].iter().any(|n| flagged(doc, p, n).is_some()))
}

fn flagged(doc: &Doc, part: &Obj, name: &str) -> Option<Obj> {
    doc.resolve(part).dict().and_then(|d| d.get(name)).cloned()
}

/// How this part of ours was asked for, when the page has it.
fn part(doc: &Doc, page: Id, name: &str) -> Option<Dict> {
    parts(doc, page).iter().find_map(|p| flagged(doc, p, name)?.dict().cloned())
}

fn take_off(doc: &mut Doc, page: Id, name: &str) {
    let mut left: Vec<Obj> = parts(doc, page).into_iter().filter(|p| flagged(doc, p, name).is_none()).collect();
    if ![NUMBERS, WATERMARK].iter().any(|n| left.iter().any(|p| flagged(doc, p, n).is_some())) {
        left.retain(|p| flagged(doc, p, APART).is_none());
    }
    let mut dict = crate::pages::on_its_own(doc, page);
    let mut resources = doc.dict_at(&dict, "Resources");
    let mut forms = doc.dict_at(&resources, "XObject");
    forms.remove(name);
    if forms.0.is_empty() { drop(resources.remove("XObject")) } else { resources.set("XObject", forms) }
    dict.set("Resources", resources);
    if left.is_empty() { drop(dict.remove("Contents")) } else { dict.set("Contents", left) }
    doc.set(page, dict);
}
