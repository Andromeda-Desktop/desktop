//! Text in a box: what a filled-in field, a typed note on the page or a stamp shows. Letters the font at hand has are
//! written with it, as every other program would; the rest (Nepali, Arabic, a letter the file's font came without) Pango
//! shapes with the fonts of this computer, on the same line, and the ones used go into the file.

use crate::doc::{Doc, packed};
use crate::encoding::{Face, Kind};
use crate::faces::{StandIn, stand_in};
use crate::fonts::Font;
use crate::legacy::{self, Keys};
use crate::object::{Dict, Id, Obj, write_real};
use crate::qpdf::Decode;
use std::cell::RefCell;
use std::collections::HashMap;

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub enum Align {
    #[default]
    Left,
    Center,
    Right,
}

#[derive(Clone, Debug)]
pub struct Style {
    pub font: Font,
    /// The font's name in the resources, and its dictionary there.
    pub name: String,
    pub resource: Obj,
    /// The family for letters of Nepal and India that the font lacks; empty for the usual one.
    pub nepali: String,
    /// The font stores Nepali as Latin letters, and this is how.
    pub old: Option<Keys>,
    /// Points; 0 picks one that fits the box.
    pub size: f64,
    /// The operators that set the colour, such as "0 g".
    pub ink: Vec<u8>,
    pub rgb: [f64; 3],
    pub align: Align,
}

#[derive(Clone, Copy, Debug, Default)]
pub struct Frame {
    pub width: f64,
    pub height: f64,
    /// Kept free on each side.
    pub pad: f64,
    pub lines: bool,
    /// One letter to each of this many equal cells.
    pub cells: Option<usize>,
    /// Words that need more room than there is get smaller, where they would be cut off otherwise.
    pub shrink: bool,
}

/// What a box shows: the operators and the resources they use.
pub struct Shown {
    pub content: Vec<u8>,
    pub resources: Dict,
    pub size: f64,
}

const LINE: f64 = 1.15;
/// For letters with marks above and below.
const TALL_LINE: f64 = 1.35;
/// The part of a letter's size its capitals take.
const CAP: f64 = 0.718;
const DESCENT: f64 = 0.21;
/// Between the baseline of a line and the bottom of its room.
const UNDER: f64 = 0.22;
const SMALLEST: f64 = 4.0;
const MULTILINE_AUTO: f64 = 12.0;

fn number(v: f64, out: &mut Vec<u8>) {
    write_real(v, out);
    out.push(b' ');
}

fn right_to_left(c: char) -> bool {
    matches!(u32::from(c), 0x0590..=0x08ff | 0xfb1d..=0xfdff | 0xfe70..=0xfeff | 0x10800..=0x10fff | 0x1e800..=0x1efff)
}

/// Scripts of South Asia and beyond whose letters join and carry marks above and below.
fn tall(c: char) -> bool {
    matches!(u32::from(c), 0x0900..=0x0dff | 0x0e00..=0x109f | 0x1780..=0x17ff | 0xa8e0..=0xa8ff)
}

/// Letters that take a line break on each side.
fn ideograph(c: char) -> bool {
    matches!(u32::from(c), 0x2e80..=0x2fdf | 0x3040..=0x30ff | 0x3400..=0x4dbf | 0x4e00..=0x9fff | 0xf900..=0xfaff | 0x2_0000..=0x3_ffff)
}

/// A letter of an alphabet that needs no shaping: all of a text's come from one font, or it looks patched.
fn plain(c: char) -> bool {
    c.is_alphanumeric() && matches!(u32::from(c), 0..=0x058f | 0x1e00..=0x1fff)
}

/// The font that writes the plain letters of a text.
#[derive(Clone, Debug)]
struct Pen {
    font: Font,
    name: String,
    resource: Obj,
}

/// Part of a line that is written in one way.
#[derive(Clone, Debug)]
struct Piece {
    /// As the pen's font stores it, or as Pango reads it.
    text: String,
    shaped: bool,
    /// At 1 point.
    wide: f64,
}

/// Sets lines of one style.
struct Setter {
    pen: Option<Pen>,
    /// How the pen stores Nepali when it is one of the old fonts: it has no Latin letters then.
    old: Option<Keys>,
    face: Face,
    /// For what the pen lacks: a list, the first that has a letter writes it.
    family: String,
    layout: pango::Layout,
    known: RefCell<HashMap<String, f64>>,
}

/// The size shaped letters are measured at, so that their widths are not rounded to a pixel.
const MEASURED: f64 = 100.0;

impl Setter {
    fn new(text: &str, style: &Style) -> Self {
        let writes = |font: &Font| text.chars().filter(|c| plain(*c)).all(|c| font.has(c));
        let mut pen = Some(Pen { font: style.font.clone(), name: style.name.clone(), resource: style.resource.clone() });
        let mut family = style.font.face.family.clone();
        if style.old.is_some() {
            pen = Some(Pen { font: style.font.clone().with_signs(), name: style.name.clone(), resource: style.resource.clone() });
            if let StandIn::Installed(name) = stand_in(&style.font) {
                family = name;
            }
        } else if !writes(&style.font) {
            let found = stand_in(&style.font);
            let standard = Font::standard(&style.font.face);
            pen = (found == StandIn::Standard && writes(&standard)).then(|| Pen {
                font: standard,
                // No other font in the file has this name.
                name: "AndromedaText".into(),
                resource: style.font.face.standard_dict().into(),
            });
            if let StandIn::Installed(name) = found {
                family = name;
            }
        }
        let family = with_nepali(&family, &style.nepali, style.font.face.kind());
        let context = crate::faces::unfitted();
        let setter = Self { pen, old: style.old, face: style.font.face.clone(), family, layout: pango::Layout::new(&context), known: RefCell::default() };
        setter.dress(&setter.layout, MEASURED, false);
        setter
    }

    fn dress(&self, layout: &pango::Layout, size: f64, hangs: bool) {
        /// The old fonts draw their letters this much smaller than others of the same size.
        const OLD: f64 = 0.85;
        let size = if self.old.is_some() { size * OLD } else { size };
        let size = if hangs { size * self.hanging() } else { size };
        layout.set_font_description(Some(&description(&self.face, &self.family, size)));
    }

    /// How much larger Nepali is to be than its font says: fonts differ in how much of the size their letters take.
    fn hanging(&self) -> f64 {
        /// The height of a consonant next to Latin letters of size 1.
        const WANTED: f64 = 0.65;
        thread_local!(static KNOWN: RefCell<HashMap<(String, Kind, bool), f64>> = RefCell::default());
        let key = (self.family.clone(), self.face.kind(), self.face.bold);
        if let Some(known) = KNOWN.with_borrow(|k| k.get(&key).copied()) {
            return known;
        }
        let layout = pango::Layout::new(&self.layout.context());
        layout.set_font_description(Some(&description(&self.face, &self.family, MEASURED)));
        layout.set_text("\u{915}");
        let line = layout.line_readonly(0);
        let above = line.map_or(0.0, |l| -f64::from(l.extents().0.y()) / f64::from(pango::SCALE) / MEASURED);
        let factor = if above > 0.2 { (WANTED / above).clamp(0.85, 1.4) } else { 1.0 };
        // Most fonts are near enough, and a size of 11 is to be 11.
        let factor = if (0.9..1.12).contains(&factor) { 1.0 } else { factor };
        KNOWN.with_borrow_mut(|k| k.insert(key, factor));
        factor
    }

    fn pieces(&self, line: &str) -> Vec<Piece> {
        #[derive(Clone, Copy, PartialEq, Eq)]
        enum By {
            Pen,
            Pango,
            Either,
        }
        let mut parts: Vec<String> = clusters(line).into_iter().map(str::to_owned).collect();
        let mut coded = vec![false; parts.len()];
        if let (Some(keys), Some(pen)) = (self.old, &self.pen) {
            for (part, coded) in parts.iter_mut().zip(&mut coded) {
                if let Some(codes) = legacy::write(part, keys, |c| pen.font.has(c)) {
                    (*part, *coded) = (codes, true);
                }
            }
        }
        let mut by: Vec<By> = parts
            .iter()
            .zip(&coded)
            .map(|(part, coded)| match &self.pen {
                Some(_) if *coded => if part.trim().is_empty() { By::Either } else { By::Pen },
                _ if self.old.is_some() => By::Pango,
                Some(pen) if part.chars().all(|c| pen.font.has(c)) => {
                    if part.chars().any(char::is_alphanumeric) { By::Pen } else { By::Either }
                }
                _ => By::Pango,
            })
            .collect();
        // Spaces and signs go with the letters on both sides of them.
        let mut i = 0;
        while i < by.len() {
            if by[i] != By::Either {
                i += 1;
                continue;
            }
            let end = (i..by.len()).find(|&j| by[j] != By::Either).unwrap_or(by.len());
            let before = i.checked_sub(1).map(|j| by[j]);
            let after = by.get(end).copied();
            let one = before == Some(By::Pango) && after.is_none_or(|a| a == By::Pango);
            by[i..end].fill(if one { By::Pango } else { By::Pen });
            i = end;
        }
        let mut out: Vec<Piece> = Vec::new();
        for (part, by) in parts.iter().zip(by) {
            let shaped = by == By::Pango;
            match out.last_mut() {
                Some(last) if last.shaped == shaped => last.text.push_str(part),
                _ => out.push(Piece { text: part.clone(), shaped, wide: 0.0 }),
            }
        }
        for piece in &mut out {
            piece.wide = match &self.pen {
                Some(pen) if !piece.shaped => pen.font.measure(&piece.text),
                _ => self.shaped_width(&piece.text),
            };
        }
        out
    }

    fn shaped_width(&self, text: &str) -> f64 {
        if let Some(known) = self.known.borrow().get(text) {
            return *known;
        }
        self.dress(&self.layout, MEASURED, text.chars().any(tall));
        self.layout.set_text(text);
        let wide = f64::from(self.layout.extents().1.width()) / f64::from(pango::SCALE) / MEASURED;
        self.known.borrow_mut().insert(text.to_owned(), wide);
        wide
    }

    fn wide(&self, line: &str) -> f64 {
        self.pieces(line).iter().map(|p| p.wide).sum()
    }

    /// Breaks at spaces and between ideographs, and inside a word that is wider than the box.
    fn wrap(&self, text: &str, size: f64, width: f64) -> Vec<String> {
        let mut out = Vec::new();
        for line in text.split('\n') {
            let mut now = String::new();
            for word in words(line) {
                if !now.is_empty() && self.wide(&(now.clone() + word.trim_end())) * size > width {
                    out.push(std::mem::take(&mut now));
                }
                if self.wide(word.trim_end()) * size <= width {
                    now.push_str(word);
                    continue;
                }
                for c in clusters(word) {
                    let longer = now.clone() + c;
                    if !now.is_empty() && self.wide(longer.trim_end()) * size > width {
                        out.push(std::mem::replace(&mut now, c.to_owned()));
                    } else {
                        now = longer;
                    }
                }
            }
            out.push(now);
        }
        out
    }
}

fn words(line: &str) -> Vec<&str> {
    let mut out = Vec::new();
    let mut from = 0;
    let mut before: Option<char> = None;
    for (at, c) in line.char_indices() {
        // A closing sign stays with what it closes.
        let apart = before.is_some_and(|b| (b == ' ' && c != ' ') || ((ideograph(b) || ideograph(c)) && c != ' ' && c.is_alphanumeric()));
        if apart && at > from {
            out.push(&line[from..at]);
            from = at;
        }
        before = Some(c);
    }
    if from < line.len() {
        out.push(&line[from..]);
    }
    out
}

/// The letters of a text as a reader counts them: a Nepali syllable with its marks is one.
fn clusters(text: &str) -> Vec<&str> {
    unicode_segmentation::UnicodeSegmentation::graphemes(text, true).collect()
}

fn spacing(text: &str) -> f64 {
    if text.chars().any(|c| tall(c) || right_to_left(c)) { TALL_LINE } else { LINE }
}

/// The size for a box that leaves it open: the largest that fits.
fn fit(style: &Style, frame: &Frame, needs: impl Fn(f64) -> (f64, f64)) -> f64 {
    let (w, h) = (frame.width - 2.0 * frame.pad, frame.height);
    if style.size > 0.0 && (!frame.shrink || frame.cells.is_some()) {
        return style.size;
    }
    if frame.lines {
        let mut size = if style.size > 0.0 { style.size } else { MULTILINE_AUTO };
        while size > SMALLEST && needs(size).1 > h - 2.0 * frame.pad {
            size -= 0.5;
        }
        return size;
    }
    if style.size > 0.0 {
        let wide = needs(1.0).0;
        return if wide * style.size > w { (w / wide * 10.0).floor().max(SMALLEST * 10.0) / 10.0 } else { style.size };
    }
    let high = h / 1.35;
    let wide = needs(1.0).0;
    let size = if frame.cells.is_none() && wide > 0.0 { high.min(w / wide) } else { high };
    (size * 4.0).floor().max(SMALLEST * 4.0) / 4.0
}

/// Draws `text` in the frame; the origin is its lower left corner.
///
/// # Errors
/// What went wrong while shaping with this computer's fonts.
pub fn draw(doc: &mut Doc, text: &str, style: &Style, frame: &Frame) -> Result<Shown, String> {
    let text = text.replace("\r\n", "\n").replace('\r', "\n");
    let text = if frame.lines { text } else { text.replace('\n', " ") };
    let setter = Setter::new(&text, style);
    if text.chars().any(right_to_left) {
        return both_ways(doc, &text, style, &setter, frame);
    }
    let line = spacing(&text);
    let inner = frame.width - 2.0 * frame.pad;
    let size = fit(style, frame, |size| {
        if frame.lines { (0.0, setter.wrap(&text, size, inner).len() as f64 * size * line) } else { (setter.wide(&text) * size, size) }
    });
    let start = |width: f64| match style.align {
        Align::Left => frame.pad,
        Align::Center => (frame.width - width) / 2.0,
        Align::Right => frame.width - frame.pad - width,
    };
    // Each piece with where it stands: from the left, and its baseline from the bottom.
    let mut put: Vec<(f64, f64, Piece)> = Vec::new();
    let mut lay = |mut x: f64, y: f64, line: &str| {
        for piece in setter.pieces(line) {
            let wide = piece.wide * size;
            put.push((x, y, piece));
            x += wide;
        }
    };
    let middle = middle(frame.height, size);
    if let Some(cells) = frame.cells.filter(|n| *n > 0) {
        let cell = frame.width / cells as f64;
        let letters = clusters(&text);
        let count = letters.len().min(cells);
        let first = match style.align {
            Align::Left => 0,
            Align::Center => (cells - count) / 2,
            Align::Right => cells - count,
        };
        for (i, c) in letters.iter().take(cells).enumerate() {
            lay((first + i) as f64 * cell + (cell - setter.wide(c) * size) / 2.0, middle, c);
        }
    } else if frame.lines {
        let mut y = frame.height - frame.pad - size * (line - UNDER);
        for line_text in setter.wrap(&text, size, inner) {
            let shown = line_text.trim_end();
            lay(start(setter.wide(shown) * size), y, shown);
            y -= size * line;
        }
    } else {
        lay(start(setter.wide(&text) * size), middle, &text);
    }

    let mut out = Vec::new();
    out.extend_from_slice(b"q ");
    for v in [frame.pad.min(1.0), frame.pad.min(1.0), frame.width - 2.0 * frame.pad.min(1.0), frame.height - 2.0 * frame.pad.min(1.0)] {
        number(v, &mut out);
    }
    out.extend_from_slice(b"re W n ");
    let mut resources = Dict::new();
    if let Some(pen) = setter.pen.as_ref().filter(|_| put.iter().any(|(.., p)| !p.shaped)) {
        out.extend_from_slice(b"BT ");
        out.extend_from_slice(&style.ink);
        out.push(b' ');
        Obj::from(pen.name.as_str()).write(&mut out);
        out.push(b' ');
        number(size, &mut out);
        out.extend_from_slice(b"Tf ");
        let mut from = (0.0, 0.0);
        for (x, y, piece) in put.iter().filter(|(.., p)| !p.shaped) {
            number(x - from.0, &mut out);
            number(y - from.1, &mut out);
            out.extend_from_slice(b"Td ");
            from = (*x, *y);
            Obj::Str(pen.font.encode(&piece.text).unwrap_or_default()).write(&mut out);
            out.extend_from_slice(b" Tj ");
        }
        out.extend_from_slice(b"ET ");
        resources.set("Font", Dict::new().with(&pen.name, pen.resource.clone()));
    }
    let shaped: Vec<_> = put.iter().filter(|(.., p)| p.shaped && !p.text.trim().is_empty()).collect();
    if !shaped.is_empty() {
        let form = drawing(doc, style, frame, |cr| {
            let layout = pangocairo::functions::create_layout(cr);
            for (x, y, piece) in &shaped {
                setter.dress(&layout, size, piece.text.chars().any(tall));
                layout.set_text(&piece.text);
                cr.move_to(*x, frame.height - y);
                if let Some(line) = layout.line_readonly(0) {
                    pangocairo::functions::show_layout_line(cr, &line);
                }
            }
        })?;
        out.extend_from_slice(b"/Text Do ");
        resources.set("XObject", Dict::new().with("Text", form));
    }
    out.push(b'Q');
    Ok(Shown { content: out, resources, size })
}

/// The width and height of lines of words at their own size.
#[must_use]
pub fn measure(text: &str, style: &Style) -> (f64, f64) {
    let setter = Setter::new(text, style);
    let wide = text.split('\n').map(|l| setter.wide(l)).fold(0.0, f64::max);
    // A line wraps when it is as wide as the box to the last unit.
    (wide * style.size + 0.5, text.split('\n').count() as f64 * style.size * spacing(text))
}

/// How far one line of words goes on: what follows it starts there.
#[must_use]
pub fn advance(text: &str, style: &Style) -> f64 {
    Setter::new(text, style).wide(text) * style.size
}

/// From the top of lines of words to the baseline of the first.
#[must_use]
pub fn first_baseline(text: &str, size: f64) -> f64 {
    size * (spacing(text) - UNDER)
}

/// The baseline that puts capitals in the middle, with room for what hangs below.
fn middle(height: f64, size: f64) -> f64 {
    ((height - CAP * size) / 2.0).max((DESCENT * size).min(height - CAP * size))
}

/// A family with the one that has the letters of Nepal and India in the same kind of font behind it.
#[must_use]
pub fn with_nepali(family: &str, nepali: &str, kind: Kind) -> String {
    let usual = if kind == Kind::Serif { "Noto Serif Devanagari" } else { "Noto Sans Devanagari" };
    let nepali = if nepali.is_empty() { usual } else { nepali };
    // A standard name stands for a font with its measures. Named here, that font comes before the Nepali one, which has
    // Latin letters of its own.
    let alike = match family {
        "Times" => ",Times New Roman,Liberation Serif,Tinos,Nimbus Roman",
        "Helvetica" => ",Arial,Liberation Sans,Arimo,Nimbus Sans",
        "Courier" => ",Courier New,Liberation Mono,Cousine,Nimbus Mono PS",
        _ => "",
    };
    if family == nepali { family.to_owned() } else { format!("{family}{alike},{nepali}") }
}

fn description(face: &Face, family: &str, size: f64) -> pango::FontDescription {
    let mut d = pango::FontDescription::new();
    let generic = match face.kind() {
        Kind::Sans => "sans-serif",
        Kind::Serif => "serif",
        Kind::Mono => "monospace",
    };
    d.set_family(&format!("{family},{generic}"));
    if face.bold {
        d.set_weight(pango::Weight::Bold);
    }
    if face.italic {
        d.set_style(pango::Style::Italic);
    }
    d.set_absolute_size(size * f64::from(pango::SCALE));
    d
}

/// What `paint` draws in a frame, as a form for `doc`.
fn drawing(doc: &mut Doc, style: &Style, frame: &Frame, paint: impl FnOnce(&cairo::Context)) -> Result<Id, String> {
    let fail = |e: cairo::Error| e.to_string();
    let surface = cairo::PdfSurface::for_stream(frame.width, frame.height, Vec::<u8>::new()).map_err(fail)?;
    let cr = cairo::Context::new(&surface).map_err(fail)?;
    let [r, g, b] = style.rgb;
    cr.set_source_rgb(r, g, b);
    paint(&cr);
    cr.show_page().map_err(fail)?;
    drop(cr);
    let bytes = surface.finish_output_stream().map_err(|e| e.error.to_string())?;
    let bytes = *bytes.downcast::<Vec<u8>>().map_err(|_| "no bytes".to_owned())?;
    page_as_form(doc, bytes)
}

/// Text with Arabic or Hebrew in it: Pango orders all of it.
fn both_ways(doc: &mut Doc, text: &str, style: &Style, setter: &Setter, frame: &Frame) -> Result<Shown, String> {
    let units = f64::from(pango::SCALE);
    let inner = frame.width - 2.0 * frame.pad;
    let layout = pango::Layout::new(&setter.layout.context());
    layout.set_text(text);
    #[allow(clippy::cast_possible_truncation)]
    if frame.lines {
        layout.set_width((inner * units) as i32);
        layout.set_wrap(pango::WrapMode::WordChar);
    }
    let size = fit(style, frame, |size| {
        setter.dress(&layout, size, false);
        let (_, logical) = layout.extents();
        (f64::from(logical.width()) / units, f64::from(logical.height()) / units)
    });
    let form = drawing(doc, style, frame, |cr| {
        let layout = pangocairo::functions::create_layout(cr);
        setter.dress(&layout, size, false);
        layout.set_text(text);
        let align = match style.align {
            Align::Left => pango::Alignment::Left,
            Align::Center => pango::Alignment::Center,
            Align::Right => pango::Alignment::Right,
        };
        if let Some(cells) = frame.cells.filter(|n| *n > 0) {
            let cell = frame.width / cells as f64;
            for (i, letter) in clusters(text).iter().take(cells).enumerate() {
                layout.set_text(letter);
                let wide = f64::from(layout.extents().1.width()) / units;
                cr.move_to((cells - 1 - i) as f64 * cell + (cell - wide) / 2.0, frame.height - middle(frame.height, size));
                if let Some(line) = layout.line_readonly(0) {
                    pangocairo::functions::show_layout_line(cr, &line);
                }
            }
        } else if frame.lines {
            #[allow(clippy::cast_possible_truncation)]
            layout.set_width((inner * units) as i32);
            layout.set_wrap(pango::WrapMode::WordChar);
            layout.set_alignment(align);
            cr.move_to(frame.pad, frame.pad + size * (TALL_LINE - UNDER) - f64::from(layout.baseline()) / units);
            pangocairo::functions::show_layout(cr, &layout);
        } else {
            let wide = f64::from(layout.extents().1.width()) / units;
            let x = match style.align {
                Align::Left => frame.pad,
                Align::Center => (frame.width - wide) / 2.0,
                Align::Right => frame.width - frame.pad - wide,
            };
            cr.move_to(x, frame.height - middle(frame.height, size));
            if let Some(line) = layout.line_readonly(0) {
                pangocairo::functions::show_layout_line(cr, &line);
            }
        }
    })?;
    let resources = Dict::new().with("XObject", Dict::new().with("Text", form));
    Ok(Shown { content: b"q /Text Do Q".to_vec(), resources, size })
}

/// The first page of a small file as a form to draw in another.
fn page_as_form(doc: &mut Doc, bytes: Vec<u8>) -> Result<Id, String> {
    let from = Doc::open(bytes, b"").map_err(|e| e.to_string())?;
    let page = *from.pages().first().ok_or("no page")?;
    let object = from.get(page.id);
    let dict = object.dict().ok_or("no page")?;
    let parts = match dict.get("Contents") {
        Some(Obj::Ref(id)) => vec![*id],
        Some(Obj::Array(items)) => items.iter().filter_map(Obj::id).collect(),
        _ => return Err("no contents".into()),
    };
    let mut content = Vec::new();
    for id in parts {
        content.extend(from.data(id, Decode::General).ok_or("contents")?);
        content.push(b'\n');
    }
    let resources = doc.import(&from, &Obj::Dict(from.dict_at(dict, "Resources")));
    let form = Dict::new()
        .with("Type", "XObject")
        .with("Subtype", "Form")
        .with("BBox", crate::object::numbers(&page.area))
        .with("Resources", resources);
    Ok(doc.add(packed(form, content)))
}
