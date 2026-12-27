//! Marks a person makes on a page: highlights, notes, strokes, pictures of a signature and typed words. Each comes
//! with its own look, so it shows the same in every program. All places are points from the top left of the page as
//! it shows.

use crate::doc::{Doc, Page, packed};
use crate::encoding::Face;
use crate::fonts::Font;
use crate::object::{Dict, Id, Obj, numbers, write_real};
use crate::near::Type;
use crate::text::{Align, Frame, Style, draw, first_baseline};

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Kind {
    Highlight = 1,
    Note = 2,
    Ink = 3,
    Stamp = 4,
    /// Another program's: a shape of many corners, a sign that something is missing.
    Other = 5,
    /// Words typed on the page.
    Text = 6,
    /// A line under words, and one through them.
    Underline = 7,
    Strike = 8,
    Arrow = 9,
    Line = 10,
    Square = 11,
    Circle = 12,
}

impl Kind {
    /// It goes from one point to another.
    #[must_use]
    pub const fn shape(self) -> bool {
        matches!(self, Self::Arrow | Self::Line | Self::Square | Self::Circle)
    }

    /// It stands on words of the page.
    #[must_use]
    pub const fn on_words(self) -> bool {
        matches!(self, Self::Highlight | Self::Underline | Self::Strike)
    }
}

/// The picture of a signature or a stamp: straight (not premultiplied) RGB and how much of it covers.
#[derive(Clone, Debug, Default)]
pub struct Picture {
    pub width: u32,
    pub height: u32,
    pub rgb: Vec<u8>,
    pub alpha: Vec<u8>,
}

impl Picture {
    /// Makes it an object of the file.
    pub(crate) fn add(&self, doc: &mut Doc) -> Id {
        let image = |bits: &str| {
            Dict::new()
                .with("Type", "XObject")
                .with("Subtype", "Image")
                .with("Width", self.width)
                .with("Height", self.height)
                .with("ColorSpace", bits)
                .with("BitsPerComponent", 8)
        };
        let rgb = image("DeviceRGB");
        if self.alpha.iter().all(|a| *a == 255) {
            let whole = crate::doc::packed(rgb.clone(), self.rgb.clone());
            // A photo is far smaller as a JPEG; drawings and pictures of a screen stay exact.
            let mut small = Vec::new();
            if let (Ok(w), Ok(h)) = (u16::try_from(self.width), u16::try_from(self.height))
                && jpeg_encoder::Encoder::new(&mut small, 90).encode(&self.rgb, w, h, jpeg_encoder::ColorType::Rgb).is_ok()
                && whole.data.as_ref().is_some_and(|d| d.len() > 4 * small.len() && d.len() > 60_000)
            {
                return doc.add_stream(rgb.with("Filter", "DCTDecode"), small);
            }
            return doc.add(whole);
        }
        let cover = doc.add_stream(image("DeviceGray"), self.alpha.clone());
        doc.add_stream(rgb.with("SMask", cover), self.rgb.clone())
    }
}

#[derive(Clone, Debug)]
pub enum New<'a> {
    /// One box for each line of words, for one of the kinds that stand on words.
    Words(Kind, &'a [[f64; 4]]),
    /// A shape, from one point to the other: their ends, or two corners of what it goes around. Then its pen.
    Shape(Kind, [f64; 4], f64),
    /// The top left corner of its icon.
    Note((f64, f64), &'a str),
    /// Strokes and their width.
    Ink(&'a [Vec<(f64, f64)>], f64),
    /// `turns`: quarter turns of the page the picture is upright for, clockwise.
    Stamp([f64; 4], &'a Picture),
    /// Where the first line begins on its baseline, and how it is written.
    Text((f64, f64), &'a str, &'a Type),
}

/// A mark that is on a page.
#[derive(Clone, Debug, PartialEq)]
pub struct Mark {
    pub id: u32,
    pub kind: Kind,
    pub area: [f64; 4],
    pub rgb: u32,
    /// From where to where a shape goes, as [`New::Shape`] has it.
    pub ends: Option<[f64; 4]>,
    /// How wide its pen is.
    pub pen: f64,
}

/// The side of a note's icon.
pub const NOTE: f64 = 20.0;
const PRINT: i64 = 4;
const MAX_MARKS: usize = 1024;

fn unit(rgb: u32) -> [f64; 3] {
    [16, 8, 0].map(|s| f64::from((rgb >> s) & 0xff) / 255.0)
}

pub(crate) fn put(out: &mut Vec<u8>, values: &[f64], op: &str) {
    for v in values {
        write_real(*v, out);
        out.push(b' ');
    }
    out.extend_from_slice(op.as_bytes());
    out.push(b'\n');
}

fn grow(area: [f64; 4], by: f64) -> [f64; 4] {
    [area[0] - by, area[1] - by, area[2] + by, area[3] + by]
}

fn around(points: impl Iterator<Item = (f64, f64)>) -> [f64; 4] {
    points.fold([f64::MAX, f64::MAX, f64::MIN, f64::MIN], |b, (x, y)| [b[0].min(x), b[1].min(y), b[2].max(x), b[3].max(y)])
}

/// Now, as a PDF date.
pub(crate) fn now() -> Obj {
    let text = glib::DateTime::now_utc().and_then(|t| t.format("D:%Y%m%d%H%M%SZ")).map(|t| t.to_string()).unwrap_or_default();
    Obj::text(&text)
}

fn look(area: [f64; 4], resources: Dict) -> Dict {
    Dict::new()
        .with("Type", "XObject")
        .with("Subtype", "Form")
        .with("BBox", numbers(&area))
        .with("Resources", resources)
}

/// The look of a highlight over quads in the page's own space: it multiplies, so black words stay black.
pub(crate) fn highlight_look(doc: &mut Doc, area: [f64; 4], quads: &[f64], rgb: [f64; 3], opaque: f64) -> Id {
    let mut out = Vec::new();
    out.extend_from_slice(b"/Multiply gs\n");
    put(&mut out, &rgb, "rg");
    for q in quads.chunks_exact(8) {
        // Corners in the order every program writes them: top left, top right, bottom left, bottom right.
        put(&mut out, &q[0..2], "m");
        put(&mut out, &q[2..4], "l");
        put(&mut out, &q[6..8], "l");
        put(&mut out, &q[4..6], "l");
        out.extend_from_slice(b"h f\n");
    }
    let state = Dict::new().with("Multiply", Dict::new().with("Type", "ExtGState").with("BM", "Multiply").with("ca", opaque));
    let mut form = look(area, Dict::new().with("ExtGState", state));
    // Without a group of its own the blend stays inside the form in some programs.
    form.set("Group", Dict::new().with("S", "Transparency").with("Type", "Group"));
    doc.add(packed(form, out))
}

/// Where a line under words or through them runs: how far up from the lower edge of their box, and how thick it is, as
/// parts of its height.
const UNDER: f64 = 0.1;
const THROUGH: f64 = 0.4;
const THICK: f64 = 0.06;

/// The look of a line under words or through them; `wave`: as spelling is marked.
fn line_look(doc: &mut Doc, area: [f64; 4], quads: &[f64], rgb: [f64; 3], up: f64, wave: bool) -> Id {
    let mut out = Vec::new();
    put(&mut out, &rgb, "RG");
    for q in quads.chunks_exact(8) {
        let at = |top: usize, bottom: usize| (q[bottom] + (q[top] - q[bottom]) * up, q[bottom + 1] + (q[top + 1] - q[bottom + 1]) * up);
        let (from, to) = (at(0, 4), at(2, 6));
        let high = (q[0] - q[4]).hypot(q[1] - q[5]);
        let thick = (high * THICK).clamp(0.5, 4.0);
        put(&mut out, &[thick], "w");
        put(&mut out, &[from.0, from.1], "m");
        let long = (to.0 - from.0).hypot(to.1 - from.1);
        if wave && long > 0.0 {
            let step = 2.0 * thick;
            let (dx, dy) = ((to.0 - from.0) / long, (to.1 - from.1) / long);
            let (mut gone, mut side) = (step, 1.0);
            while gone < long {
                put(&mut out, &[from.0 + dx * gone - dy * side * thick, from.1 + dy * gone + dx * side * thick], "l");
                gone += step;
                side = -side;
            }
        } else {
            put(&mut out, &[to.0, to.1], "l");
        }
        out.extend_from_slice(b"S\n");
    }
    doc.add(packed(look(area, Dict::new()), out))
}

/// The look of a mark on words, of any kind.
fn words_look(doc: &mut Doc, kind: Kind, wave: bool, quads: &[f64], rgb: [f64; 3]) -> ([f64; 4], Id) {
    let area = around(quads.chunks_exact(2).map(|p| (p[0], p[1])));
    let look = match kind {
        Kind::Underline => line_look(doc, area, quads, rgb, UNDER, wave),
        Kind::Strike => line_look(doc, area, quads, rgb, THROUGH, false),
        _ => highlight_look(doc, area, quads, rgb, 1.0),
    };
    (area, look)
}

/// A line, a box or a circle, in the page's own space.
#[derive(Clone, Debug)]
struct Drawn {
    kind: Kind,
    ends: [f64; 4],
    /// An arrow's head at its start and its end.
    heads: [bool; 2],
    pen: f64,
    dash: Vec<f64>,
    fill: Option<[f64; 3]>,
}

impl Drawn {
    /// How long the head of an arrow is.
    fn head(&self) -> f64 {
        5.0 + 3.5 * self.pen
    }

    /// How far its look goes past its ends.
    fn past(&self) -> f64 {
        if self.heads == [false; 2] { self.pen / 2.0 + 0.5 } else { self.head() / 2.0 + self.pen }
    }

    fn area(&self) -> [f64; 4] {
        let [x0, y0, x1, y1] = self.ends;
        grow([x0.min(x1), y0.min(y1), x0.max(x1), y0.max(y1)], self.past())
    }

    fn look(&self, doc: &mut Doc, rgb: [f64; 3]) -> Id {
        /// How far the handles of a curve reach to make a quarter of a circle.
        const ROUND: f64 = 0.552_284_75;
        let mut out = Vec::new();
        put(&mut out, &rgb, "RG");
        if let Some(fill) = &self.fill {
            put(&mut out, fill, "rg");
        }
        put(&mut out, &[self.pen], "w 1 J 1 j");
        if !self.dash.is_empty() {
            out.push(b'[');
            put(&mut out, &self.dash, "] 0 d");
        }
        let [x0, y0, x1, y1] = self.ends;
        let paint = if self.fill.is_some() { "B" } else { "S" };
        match self.kind {
            Kind::Square => {
                put(&mut out, &[x0.min(x1), y0.min(y1), (x1 - x0).abs(), (y1 - y0).abs()], "re");
                put(&mut out, &[], paint);
            }
            Kind::Circle => {
                let (cx, cy) = (f64::midpoint(x0, x1), f64::midpoint(y0, y1));
                let (rx, ry) = ((x1 - x0).abs() / 2.0, (y1 - y0).abs() / 2.0);
                put(&mut out, &[cx + rx, cy], "m");
                for (c, s) in [(1.0, 0.0), (0.0, 1.0), (-1.0, 0.0), (0.0, -1.0)] {
                    // From one quarter to the next, against the clock.
                    let (nc, ns) = (-s, c);
                    put(&mut out, &[
                        cx + rx * (c + ROUND * nc), cy + ry * (s + ROUND * ns), cx + rx * (nc + ROUND * c), cy + ry * (ns + ROUND * s),
                        cx + rx * nc, cy + ry * ns,
                    ], "c");
                }
                put(&mut out, &[], "h");
                put(&mut out, &[], paint);
            }
            _ => {
                put(&mut out, &[x0, y0], "m");
                put(&mut out, &[x1, y1], "l S");
                if !self.dash.is_empty() {
                    out.extend_from_slice(b"[] 0 d\n");
                }
                let long = (x1 - x0).hypot(y1 - y0);
                if long > 0.0 {
                    let (dx, dy) = ((x1 - x0) / long, (y1 - y0) / long);
                    // Not longer than half of a short arrow.
                    let head = self.head().min(long / 2.0);
                    for (on, (x, y), way) in [(self.heads[0], (x0, y0), 1.0), (self.heads[1], (x1, y1), -1.0)] {
                        if on {
                            let (bx, by) = (x + way * dx * head, y + way * dy * head);
                            put(&mut out, &[bx - dy * head / 2.0, by + dx * head / 2.0], "m");
                            put(&mut out, &[x, y], "l");
                            put(&mut out, &[bx + dy * head / 2.0, by - dx * head / 2.0], "l S");
                        }
                    }
                }
            }
        }
        doc.add(packed(look(self.area(), Dict::new()), out))
    }

    /// Puts it into the mark's dictionary.
    fn write(&self, doc: &mut Doc, mark: &mut Dict, rgb: [f64; 3]) {
        let area = self.area();
        mark.set("Rect", numbers(&area));
        mark.set("C", numbers(&rgb));
        let mut border = Dict::new().with("W", self.pen).with("S", if self.dash.is_empty() { "S" } else { "D" });
        if !self.dash.is_empty() {
            border.set("D", numbers(&self.dash));
        }
        mark.set("BS", border);
        if matches!(self.kind, Kind::Arrow | Kind::Line) {
            mark.set("L", numbers(&self.ends));
            let end = |on: bool| Obj::from(if on { "OpenArrow" } else { "None" });
            mark.set("LE", self.heads.map(end).to_vec());
        } else {
            mark.set("RD", numbers(&[self.past(); 4]));
        }
        let look = self.look(doc, rgb);
        mark.set("AP", Dict::new().with("N", look));
    }

    /// Reads one that this or another program made; none when there is something about it that is not known here.
    fn read(doc: &Doc, dict: &Dict) -> Option<Self> {
        let kind = kind_of(doc, dict).filter(|k| k.shape())?;
        let border = doc.dict_at(dict, "BS");
        let pen = doc.at(&border, "W").number().unwrap_or(1.0);
        let dash = if border.is("S", "D") { doc.numbers_at(&border, "D") } else { Vec::new() };
        if dict.get("BE").is_some() || !(0.0..=100.0).contains(&pen) || !(border.get("S").is_none() || border.is("S", "S") || !dash.is_empty()) {
            return None;
        }
        let fill = <[f64; 3]>::try_from(doc.numbers_at(dict, "IC")).ok();
        if matches!(kind, Kind::Arrow | Kind::Line) {
            let ends = <[f64; 4]>::try_from(doc.numbers_at(dict, "L")).ok()?;
            let mut heads = [false; 2];
            for (head, name) in heads.iter_mut().zip(doc.at(dict, "LE").array().unwrap_or_default()) {
                *head = match name.name()? {
                    b"None" => false,
                    b"OpenArrow" | b"ClosedArrow" => true,
                    _ => return None,
                };
            }
            return Some(Self { kind, ends, heads, pen, dash, fill: None });
        }
        let r = <[f64; 4]>::try_from(doc.numbers_at(dict, "Rect")).ok()?;
        let d = <[f64; 4]>::try_from(doc.numbers_at(dict, "RD")).unwrap_or([pen / 2.0; 4]);
        let ends = [r[0].min(r[2]) + d[0], r[1].min(r[3]) + d[1], r[0].max(r[2]) - d[2], r[1].max(r[3]) - d[3]];
        (ends[0] < ends[2] && ends[1] < ends[3]).then_some(Self { kind, ends, heads: [false; 2], pen, dash, fill })
    }
}

/// Two points of the page as it shows in its own space, or the way back.
fn both(points: [f64; 4], f: impl Fn(f64, f64) -> (f64, f64)) -> [f64; 4] {
    let (a, b) = (f(points[0], points[1]), f(points[2], points[3]));
    [a.0, a.1, b.0, b.1]
}

fn ink_look(doc: &mut Doc, area: [f64; 4], strokes: &[Vec<(f64, f64)>], width: f64, rgb: [f64; 3]) -> Id {
    let mut out = Vec::new();
    put(&mut out, &rgb, "RG");
    put(&mut out, &[width], "w 1 J 1 j");
    for stroke in strokes {
        for (i, (x, y)) in stroke.iter().enumerate() {
            put(&mut out, &[*x, *y], if i == 0 { "m" } else { "l" });
        }
        if let [(x, y)] = stroke.as_slice() {
            put(&mut out, &[*x, *y], "l"); // a dot
        }
        out.extend_from_slice(b"S\n");
    }
    doc.add(packed(look(area, Dict::new()), out))
}

/// A form `w` x `h` as the reader sees it, that stays upright on a turned page.
pub(crate) fn upright(page: &Page, w: f64, h: f64, resources: Dict) -> Dict {
    look([0.0, 0.0, w, h], resources).with("Matrix", numbers(&page.upright(w, h)))
}

/// Free on each side of typed words, in points.
pub const PAD: f64 = 2.0;

pub(crate) fn style_of(doc: &Doc, kind: &Type) -> Style {
    let rgb = unit(kind.rgb);
    let mut ink = Vec::new();
    put(&mut ink, &rgb, "rg");
    let id = (kind.font, 0);
    let own = doc.get(id);
    let (family, nepali) = kind.family.split_once(',').unwrap_or((&kind.family, ""));
    let own = own.dict().filter(|d| kind.font != 0 && d.is("Type", "Font"));
    let (font, resource) = own.map_or_else(
        || {
            let face = Face { bold: kind.bold, italic: kind.italic, ..Face::from_name(family) };
            let standard = matches!(face.family.as_str(), "Helvetica" | "Times" | "Courier");
            let resource = Obj::from(face.standard_dict());
            (if standard { Font::standard(&face) } else { Font::missing(Face { family: family.to_owned(), ..face }) }, resource)
        },
        |d| (Font::read(doc, d), Obj::Ref(id)),
    );
    let old = if kind.font == 0 { None } else { doc.old_font(id) };
    Style { font, name: "Typed".into(), resource, nepali: nepali.to_owned(), old, size: kind.size, ink, rgb, align: Align::Left }
}

fn text_look(doc: &mut Doc, page: &Page, text: &str, kind: &Type) -> Result<(Id, f64, f64), String> {
    let style = style_of(doc, kind);
    let (w, h) = crate::text::measure(text, &style);
    let frame = Frame { width: w + 2.0 * PAD, height: h + 2.0 * PAD, pad: PAD, lines: true, cells: None, shrink: false };
    let shown = draw(doc, text, &style, &frame)?;
    Ok((doc.add(packed(upright(page, frame.width, frame.height, shown.resources), shown.content)), frame.width, frame.height))
}

/// How typed words were written, kept with them.
fn typed_dict(kind: &Type) -> Dict {
    let mut out = Dict::new()
        .with("Family", Obj::text(&kind.family))
        .with("Bold", Obj::Bool(kind.bold))
        .with("Italic", Obj::Bool(kind.italic));
    if kind.font != 0 {
        out.set("Font", Obj::Ref((kind.font, 0)));
    }
    out
}

/// How the words of a mark are written, and the baseline of their first line.
#[must_use]
pub fn typed(doc: &Doc, id: u32) -> Option<(Type, f64)> {
    let size = letter_size(doc, id)?;
    let (_, page, at) = find(doc, id)?;
    let object = doc.get(at);
    let dict = object.dict()?;
    let own = doc.dict_at(dict, "AndromedaType");
    let flag = |key: &str| matches!(doc.at(&own, key), Obj::Bool(true));
    let kind = Type {
        font: own.get("Font").and_then(Obj::id).map_or(0, |f| f.0),
        family: doc.text_at(&own, "Family").unwrap_or_else(|| "Helvetica".into()),
        bold: flag("Bold"),
        italic: flag("Italic"),
        size,
        rgb: rgb_of(doc, dict),
    };
    let area = page.rect_to_shown(<[f64; 4]>::try_from(doc.numbers_at(dict, "Rect")).ok()?);
    let text = doc.text_at(dict, "Contents").unwrap_or_default();
    Some((kind, area[1] + PAD * size / text_size(doc, dict).max(1.0) + first_baseline(&text, size)))
}

/// Puts a mark on page `index`, as an edit of its own. Returns its id.
///
/// # Errors
/// Why it cannot go there.
pub fn add(doc: &mut Doc, index: u32, new: &New<'_>, rgb: u32) -> Result<u32, String> {
    add_by(doc, index, new, rgb, "")
}

/// [`add`], with the name of who made it.
///
/// # Errors
/// Why it cannot go there.
pub fn add_by(doc: &mut Doc, index: u32, new: &New<'_>, rgb: u32, author: &str) -> Result<u32, String> {
    let result = put_mark(doc, index, new, rgb);
    if let Ok(id) = &result
        && !author.is_empty()
    {
        doc.change(*id, |d| d.set("T", Obj::text(author)));
    }
    match result {
        Ok(id) => {
            doc.commit(vec![index]);
            Ok(id.0)
        }
        Err(e) => {
            doc.rollback();
            Err(e)
        }
    }
}

fn put_mark(doc: &mut Doc, index: u32, new: &New<'_>, rgb: u32) -> Result<Id, String> {
    let page = *doc.pages().get(index as usize).ok_or("no such page")?;
    let color = unit(rgb);
    let mut mark = Dict::new().with("Type", "Annot").with("F", PRINT).with("M", now()).with("CreationDate", now()).with("P", page.id);
    match new {
        New::Words(kind, lines) => {
            let mut quads = Vec::new();
            for r in *lines {
                for (x, y) in [(r[0], r[1]), (r[2], r[1]), (r[0], r[3]), (r[2], r[3])] {
                    let (x, y) = page.to_page(x, y);
                    quads.extend([x, y]);
                }
            }
            let (area, look) = words_look(doc, *kind, false, &quads, color);
            mark.set("Subtype", match kind {
                Kind::Underline => "Underline",
                Kind::Strike => "StrikeOut",
                _ => "Highlight",
            });
            mark.set("Rect", numbers(&area));
            mark.set("QuadPoints", numbers(&quads));
            mark.set("C", numbers(&color));
            mark.set("AP", Dict::new().with("N", look));
        }
        New::Shape(kind, ends, pen) => {
            mark.set("Subtype", match kind {
                Kind::Square => "Square",
                Kind::Circle => "Circle",
                _ => "Line",
            });
            let ends = both(*ends, |x, y| page.to_page(x, y));
            let shape = Drawn { kind: *kind, ends, heads: [false, *kind == Kind::Arrow], pen: *pen, dash: Vec::new(), fill: None };
            shape.write(doc, &mut mark, color);
        }
        New::Note((x, y), text) => {
            mark.set("Subtype", "Text");
            mark.set("Name", "Note");
            // The icon keeps its size and stays upright at every zoom.
            mark.set("F", PRINT | 8 | 16);
            mark.set("Rect", numbers(&page.rect_to_page([*x, *y, x + NOTE, y + NOTE])));
            mark.set("Contents", Obj::text(text));
            mark.set("C", numbers(&color));
        }
        New::Ink(strokes, width) => {
            let strokes: Vec<Vec<(f64, f64)>> =
                strokes.iter().map(|s| s.iter().map(|&(x, y)| page.to_page(x, y)).collect()).collect();
            let area = grow(around(strokes.iter().flatten().copied()), *width);
            let list = strokes.iter().map(|s| numbers(&s.iter().flat_map(|&(x, y)| [x, y]).collect::<Vec<_>>())).collect::<Vec<_>>();
            mark.set("Subtype", "Ink");
            mark.set("Rect", numbers(&area));
            mark.set("InkList", list);
            mark.set("C", numbers(&color));
            mark.set("BS", Dict::new().with("W", *width).with("S", "S"));
            let look = ink_look(doc, area, &strokes, *width, color);
            mark.set("AP", Dict::new().with("N", look));
        }
        New::Stamp(area, picture) => {
            let (w, h) = (area[2] - area[0], area[3] - area[1]);
            let image = picture.add(doc);
            let resources = Dict::new().with("XObject", Dict::new().with("Picture", image));
            let mut out = Vec::new();
            put(&mut out, &[w, 0.0, 0.0, h, 0.0, 0.0], "cm /Picture Do");
            let look = doc.add(packed(upright(&page, w, h, resources), out));
            mark.set("Subtype", "Stamp");
            mark.set("Rect", numbers(&page.rect_to_page(*area)));
            mark.set("AP", Dict::new().with("N", look));
        }
        New::Text((x, y), text, kind) => {
            let kind = Type { rgb, ..(*kind).clone() };
            let (look, w, h) = text_look(doc, &page, text, &kind)?;
            let (left, top) = (x - PAD, y - first_baseline(text, kind.size) - PAD);
            mark.set("Subtype", "FreeText");
            mark.set("IT", "FreeTextTypeWriter");
            mark.set("Rect", numbers(&page.rect_to_page([left, top, left + w, top + h])));
            mark.set("Contents", Obj::text(text));
            mark.set("DA", Obj::Str(typed_look(&color, kind.size)));
            mark.set("BS", Dict::new().with("W", 0));
            mark.set("AndromedaType", typed_dict(&kind));
            mark.set("AP", Dict::new().with("N", look));
        }
    }
    let id = doc.add(mark);
    change_list(doc, page.id, |list| list.push(Obj::Ref(id)));
    Ok(id)
}

/// Changes a page's list of marks, wherever the file keeps it.
pub(crate) fn change_list(doc: &mut Doc, page: Id, f: impl FnOnce(&mut Vec<Obj>)) {
    let object = doc.get(page);
    let Some(dict) = object.dict() else { return };
    let mut list = doc.at(dict, "Annots").array().unwrap_or_default().to_vec();
    f(&mut list);
    match dict.get("Annots") {
        Some(Obj::Ref(id)) if doc.get(*id).array().is_some() => doc.set(*id, list),
        _ => doc.change(page, |d| d.set("Annots", list)),
    }
}

/// Marks some programs keep inside the page's list get objects of their own, so that each has an id.
pub(crate) fn settle_list(doc: &mut Doc, page: Id) {
    let list = doc.get(page).dict().map(|d| doc.at(d, "Annots")).and_then(|a| a.array().map(<[Obj]>::to_vec)).unwrap_or_default();
    if !list.iter().any(|v| matches!(v, Obj::Dict(_))) {
        return;
    }
    let list = list.into_iter().map(|v| if let Obj::Dict(d) = v { Obj::Ref(doc.add(d)) } else { v }).collect::<Vec<_>>();
    change_list(doc, page, |l| *l = list);
}

/// A mark that answers another one, or says how that one stands: it has no place of its own.
pub(crate) fn answers(dict: &Dict) -> bool {
    dict.get("IRT").is_some() && !dict.is("RT", "Group")
}

pub(crate) fn kind_of(doc: &Doc, dict: &Dict) -> Option<Kind> {
    Some(match dict.get("Subtype")?.name()? {
        b"Highlight" => Kind::Highlight,
        b"Text" => Kind::Note,
        b"Ink" => Kind::Ink,
        b"Stamp" => Kind::Stamp,
        b"FreeText" => Kind::Text,
        b"Underline" | b"Squiggly" => Kind::Underline,
        b"StrikeOut" => Kind::Strike,
        b"Line" => {
            let ends = doc.at(dict, "LE");
            let arrow = ends.array().unwrap_or_default().iter().any(|n| n.name().is_some_and(|n| n.ends_with(b"Arrow")));
            if arrow { Kind::Arrow } else { Kind::Line }
        }
        b"Square" => Kind::Square,
        b"Circle" => Kind::Circle,
        b"Polygon" | b"PolyLine" | b"Caret" => Kind::Other,
        _ => return None,
    })
}

fn rgb_of(doc: &Doc, dict: &Dict) -> u32 {
    // The colour of typed words is with their size; /C is what is behind them.
    let c = if kind_of(doc, dict) == Some(Kind::Text) { ink_of(doc, dict) } else { doc.numbers_at(dict, "C") };
    let rgb = match c.as_slice() {
        [v] => [*v; 3],
        [r, g, b] => [*r, *g, *b],
        [c, m, y, k] => [c, m, y].map(|v| (1.0 - v) * (1.0 - k)),
        _ => [0.0; 3],
    };
    #[allow(clippy::cast_possible_truncation, clippy::cast_sign_loss)]
    rgb.iter().fold(0, |out, v| out << 8 | (v.clamp(0.0, 1.0) * 255.0).round() as u32)
}

/// The marks a person made on a page, the bottom one first; hidden and locked ones are left out.
pub fn list(doc: &mut Doc, index: u32) -> Vec<Mark> {
    // Hidden, no view, read only, locked.
    const LEFT_OUT: i64 = 2 | 32 | 64 | 128;
    let Some(page) = doc.pages().get(index as usize).copied() else { return Vec::new() };
    // Marks that are written into the page itself get a name of their own; a sealed file is left as it is until it is changed.
    if !crate::form::sealed(doc) {
        settle_list(doc, page.id);
    }
    let object = doc.get(page.id);
    let Some(dict) = object.dict() else { return Vec::new() };
    let mut out = Vec::new();
    for item in doc.at(dict, "Annots").array().unwrap_or_default() {
        let Some(id) = item.id() else { continue };
        let mark = doc.get(id);
        let Some(d) = mark.dict() else { continue };
        let Some(kind) = kind_of(doc, d).filter(|_| !answers(d)) else { continue };
        if doc.at(d, "F").int().unwrap_or(0) & LEFT_OUT != 0 {
            continue;
        }
        let Ok(rect) = <[f64; 4]>::try_from(doc.numbers_at(d, "Rect")) else { continue };
        let shape = Drawn::read(doc, d);
        let ends = shape.as_ref().map(|s| both(s.ends, |x, y| page.to_shown(x, y)));
        out.push(Mark { id: id.0, kind, area: page.rect_to_shown(rect), rgb: rgb_of(doc, d), ends, pen: shape.map_or(0.0, |s| s.pen) });
        if out.len() == MAX_MARKS {
            break;
        }
    }
    out
}

/// The page a mark is on and its object.
pub(crate) fn find(doc: &Doc, id: u32) -> Option<(u32, Page, Id)> {
    let on = |page: &Page| {
        let object = doc.get(page.id);
        doc.at(object.dict()?, "Annots").array()?.iter().filter_map(Obj::id).find(|a| a.0 == id)
    };
    let pages = doc.pages();
    (0u32..).zip(pages.iter()).find_map(|(i, page)| Some((i, *page, on(page)?)))
}

/// Takes a mark away, with the window some programs give its words. Returns its page.
pub fn remove(doc: &mut Doc, id: u32) -> Option<u32> {
    let index = take_out(doc, id)?;
    doc.commit(vec![index]);
    Some(index)
}

/// The size of typed words in points, as the page shows them: a mark that was stretched has larger ones than it says.
#[must_use]
pub fn letter_size(doc: &Doc, id: u32) -> Option<f64> {
    let (.., id) = find(doc, id)?;
    let object = doc.get(id);
    let dict = object.dict().filter(|d| kind_of(doc, d) == Some(Kind::Text))?;
    let size = text_size(doc, dict);
    let short = |a: &[f64]| if a.len() == 4 { (a[3] - a[1]).abs().min((a[2] - a[0]).abs()) } else { 0.0 };
    let look = doc.at(&doc.dict_at(dict, "AP"), "N");
    let (now, own) = (short(&doc.numbers_at(dict, "Rect")), look.dict().map_or(0.0, |d| short(&doc.numbers_at(d, "BBox"))));
    Some(if now > 0.0 && own > 0.0 { size * now / own } else { size })
}

/// Gives a note or typed words another text, and the words another look, as one edit. Returns the page and the mark's id, a new one for typed words.
///
/// # Errors
/// When there is no such mark, or it says nothing.
pub fn rewrite(doc: &mut Doc, id: u32, text: &str, other: Option<&Type>) -> Result<(u32, u32), String> {
    let result = say(doc, id, text, other);
    if let Ok((index, _)) = &result {
        doc.commit(vec![*index]);
    } else {
        doc.rollback();
    }
    result
}

/// `rewrite`, as a part of the edit under way.
pub(crate) fn say(doc: &mut Doc, id: u32, text: &str, other: Option<&Type>) -> Result<(u32, u32), String> {
    let (index, page, at) = find(doc, id).ok_or("no such mark")?;
    let object = doc.get(at);
    let dict = object.dict().ok_or("no such mark")?;
    match kind_of(doc, dict) {
        Some(Kind::Note) => {
            if text.trim().is_empty() {
                return Err("a note without words".into());
            }
            doc.change(at, |d| {
                d.set("Contents", Obj::text(text));
                d.set("M", now());
                d.remove("RC");
            });
            Ok((index, id))
        }
        Some(Kind::Text) => {
            let (mut kind, baseline) = typed(doc, id).ok_or("no place")?;
            let pad = PAD * kind.size / text_size(doc, dict).max(1.0);
            if let Some(other) = other {
                kind = other.clone();
            }
            if !(1.0..=400.0).contains(&kind.size) {
                kind.size = 12.0;
            }
            // The first letter stays where it is.
            let area = page.rect_to_shown(<[f64; 4]>::try_from(doc.numbers_at(dict, "Rect")).map_err(|_| "no place")?);
            let left = area[0] + pad;
            take_out(doc, id);
            let new = put_mark(doc, index, &New::Text((left, baseline), text, &kind), kind.rgb)?;
            Ok((index, new.0))
        }
        Some(_) => {
            // What someone says about a mark; without words nothing is said.
            doc.change(at, |d| {
                if text.trim().is_empty() {
                    drop(d.remove("Contents"));
                } else {
                    d.set("Contents", Obj::text(text));
                }
                d.set("M", now());
                d.remove("RC");
            });
            Ok((index, id))
        }
        None => Err("it has no words".into()),
    }
}

fn take_out(doc: &mut Doc, id: u32) -> Option<u32> {
    let (index, page, id) = find(doc, id)?;
    settle_list(doc, page.id);
    let object = doc.get(page.id);
    let all: Vec<(Id, Dict)> = object.dict().map(|d| doc.at(d, "Annots")).and_then(|a| {
        Some(a.array()?.iter().filter_map(Obj::id).filter_map(|id| Some((id, doc.get(id).dict()?.clone()))).collect())
    }).unwrap_or_default();
    // With it goes what was answered to it, and the windows of their words.
    let mut gone = vec![id];
    let mut at = 0;
    while at < gone.len() {
        let of = gone[at];
        for (other, dict) in &all {
            let belongs = dict.get("IRT").and_then(Obj::id) == Some(of);
            let window = dict.is("Subtype", "Popup") && dict.get("Parent").and_then(Obj::id) == Some(of);
            if (belongs || window) && !gone.contains(other) {
                gone.push(*other);
            }
        }
        if let Some(popup) = all.iter().find(|a| a.0 == of).and_then(|a| a.1.get("Popup").and_then(Obj::id)).filter(|p| !gone.contains(p)) {
            gone.push(popup);
        }
        at += 1;
    }
    change_list(doc, page.id, |list| list.retain(|v| v.id().is_none_or(|v| !gone.contains(&v))));
    for id in gone {
        doc.free(id);
    }
    Some(index)
}

/// Gives a mark another colour.
///
/// # Errors
/// When there is no such mark, or its words could not be drawn.
pub fn recolor(doc: &mut Doc, id: u32, rgb: u32) -> Result<u32, String> {
    let (index, page, id) = find(doc, id).ok_or("no such mark")?;
    let color = unit(rgb);
    let object = doc.get(id);
    let dict = object.dict().ok_or("no such mark")?.clone();
    let quads = doc.numbers_at(&dict, "QuadPoints");
    let shape = Drawn::read(doc, &dict);
    let look = match kind_of(doc, &dict) {
        Some(kind) if kind.on_words() && quads.len() >= 8 => Some(words_look(doc, kind, dict.is("Subtype", "Squiggly"), &quads, color).1),
        Some(kind) if kind.shape() && shape.is_some() => shape.map(|s| s.look(doc, color)),
        Some(Kind::Ink) => {
            let strokes: Vec<Vec<(f64, f64)>> = doc
                .at(&dict, "InkList")
                .array()
                .unwrap_or_default()
                .iter()
                .map(|s| {
                    let s = doc.resolve(s);
                    let n: Vec<f64> = s.array().unwrap_or_default().iter().filter_map(|v| doc.resolve(v).number()).collect();
                    n.chunks_exact(2).map(|p| (p[0], p[1])).collect()
                })
                .collect();
            let width = doc.at(&doc.dict_at(&dict, "BS"), "W").number().unwrap_or(1.0);
            let area = <[f64; 4]>::try_from(doc.numbers_at(&dict, "Rect")).map_err(|_| "no place")?;
            Some(ink_look(doc, area, &strokes, width, color))
        }
        Some(Kind::Text) => {
            let kind = typed(doc, id.0).map(|t| t.0).unwrap_or_default();
            let kind = Type { rgb, size: text_size(doc, &dict), ..kind };
            let text = doc.text_at(&dict, "Contents").unwrap_or_default();
            let look = match text_look(doc, &page, &text, &kind) {
                Ok((look, ..)) => look,
                Err(e) => {
                    doc.rollback();
                    return Err(e);
                }
            };
            Some(look)
        }
        // Programs draw a note's icon and the rest from their colour when there is no look.
        _ => None,
    };
    let typed = (kind_of(doc, &dict) == Some(Kind::Text)).then(|| typed_look(&color, text_size(doc, &dict)));
    doc.change(id, |d| {
        match typed {
            Some(typed) => d.set("DA", Obj::Str(typed)),
            None => d.set("C", numbers(&color)),
        }
        d.set("M", now());
        match look {
            Some(look) => d.set("AP", Dict::new().with("N", look)),
            None => drop(d.remove("AP")),
        }
    });
    doc.commit(vec![index]);
    Ok(index)
}

/// The colour and size of typed words as a form's text has them.
fn typed_look(color: &[f64; 3], size: f64) -> Vec<u8> {
    let mut da = Vec::new();
    put(&mut da, color, "rg");
    put(&mut da, &[], "/Helv");
    put(&mut da, &[size], "Tf");
    da.iter_mut().filter(|b| **b == b'\n').for_each(|b| *b = b' ');
    da
}

/// The colour in that text: gray, RGB or CMYK numbers.
fn ink_of(doc: &Doc, dict: &Dict) -> Vec<f64> {
    let da = doc.at(dict, "DA").string().map(<[u8]>::to_vec).unwrap_or_default();
    let words: Vec<String> = String::from_utf8_lossy(&da).split_whitespace().map(str::to_owned).collect();
    for (op, n) in [("rg", 3), ("g", 1), ("k", 4)] {
        if let Some(at) = words.iter().position(|w| w == op).filter(|at| *at >= n) {
            return words[at - n..at].iter().filter_map(|w| w.parse().ok()).collect();
        }
    }
    Vec::new()
}

/// The size of typed words.
fn text_size(doc: &Doc, dict: &Dict) -> f64 {
    let da = doc.at(dict, "DA").string().map(<[u8]>::to_vec).unwrap_or_default();
    let words: Vec<String> = String::from_utf8_lossy(&da).split_whitespace().map(str::to_owned).collect();
    words.iter().position(|w| w == "Tf").and_then(|i| words.get(i.checked_sub(1)?)).and_then(|w| w.parse().ok()).unwrap_or(12.0)
}

/// Puts a mark at another place or size: a picture keeps its own, and the rest moves.
pub fn place(doc: &mut Doc, id: u32, area: [f64; 4]) -> Option<u32> {
    let (index, page, id) = find(doc, id)?;
    // The look stretches with the rectangle; a program that draws strokes itself would use the old points.
    doc.change(id, |d| {
        d.set("Rect", numbers(&page.rect_to_page(area)));
        d.set("M", now());
    });
    doc.commit(vec![index]);
    Some(index)
}

/// Takes a shape to other ends, with another pen when there is one. Returns its page.
pub fn reshape(doc: &mut Doc, id: u32, ends: [f64; 4], pen: Option<f64>) -> Option<u32> {
    let (index, page, id) = find(doc, id)?;
    let object = doc.get(id);
    let mut dict = object.dict()?.clone();
    let mut shape = Drawn::read(doc, &dict)?;
    let rgb = unit(rgb_of(doc, &dict));
    shape.ends = both(ends, |x, y| page.to_page(x, y));
    shape.pen = pen.unwrap_or(shape.pen);
    shape.write(doc, &mut dict, rgb);
    dict.set("M", now());
    doc.set(id, dict);
    doc.commit(vec![index]);
    Some(index)
}

/// What a mark says and who made it.
#[must_use]
pub fn words(doc: &Doc, id: u32) -> Option<(String, String)> {
    let (.., id) = find(doc, id)?;
    let object = doc.get(id);
    let dict = object.dict()?;
    Some((doc.text_at(dict, "Contents").unwrap_or_default(), doc.text_at(dict, "T").unwrap_or_default()))
}
