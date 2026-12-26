//! Text in a box: what a filled-in field, a typed note on the page or a stamp shows. Letters the field's own font has
//! are written with it, as every other program would; for the rest (Nepali, Arabic, emoji) Pango shapes them with the
//! fonts of this computer, and the ones used go into the file.

use crate::doc::{Doc, packed};
use crate::encoding::{Face, Kind, SimpleFont};
use crate::object::{Dict, Id, Obj, write_real};
use crate::qpdf::Decode;

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub enum Align {
    #[default]
    Left,
    Center,
    Right,
}

#[derive(Clone, Debug)]
pub struct Style {
    pub font: SimpleFont,
    /// The font's name in the resources, and its dictionary there.
    pub name: String,
    pub resource: Obj,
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
}

/// What a box shows: the operators and the resources they use.
pub struct Shown {
    pub content: Vec<u8>,
    pub resources: Dict,
    pub size: f64,
}

const LINE: f64 = 1.15;
/// The part of a letter's size its capitals take.
const CAP: f64 = 0.718;
const DESCENT: f64 = 0.21;
const SMALLEST: f64 = 4.0;
const MULTILINE_AUTO: f64 = 12.0;

fn number(v: f64, out: &mut Vec<u8>) {
    write_real(v, out);
    out.push(b' ');
}

/// Breaks at spaces, and inside a word that is wider than the box.
fn wrap(font: &SimpleFont, text: &str, size: f64, width: f64) -> Vec<String> {
    let mut out = Vec::new();
    for line in text.split('\n') {
        let mut now = String::new();
        for word in line.split_inclusive(' ') {
            if !now.is_empty() && font.measure(&(now.clone() + word.trim_end())) * size > width {
                out.push(std::mem::take(&mut now));
            }
            if font.measure(word.trim_end()) * size <= width {
                now.push_str(word);
                continue;
            }
            for c in word.chars() {
                now.push(c);
                if now.chars().count() > 1 && font.measure(now.trim_end()) * size > width {
                    now.pop();
                    out.push(std::mem::replace(&mut now, c.to_string()));
                }
            }
        }
        out.push(now);
    }
    out
}

/// The size for a box that leaves it open: the largest that fits.
fn fit(style: &Style, frame: &Frame, needs: impl Fn(f64) -> (f64, f64)) -> f64 {
    if style.size > 0.0 {
        return style.size;
    }
    let (w, h) = (frame.width - 2.0 * frame.pad, frame.height);
    if frame.lines {
        let mut size = MULTILINE_AUTO;
        while size > SMALLEST && needs(size).1 > h - 2.0 * frame.pad {
            size -= 0.5;
        }
        return size;
    }
    let tall = h / 1.35;
    let wide = needs(1.0).0;
    let size = if frame.cells.is_none() && wide > 0.0 { tall.min(w / wide) } else { tall };
    (size * 4.0).floor().max(SMALLEST * 4.0) / 4.0
}

/// Draws `text` in the frame; the origin is its lower left corner.
///
/// # Errors
/// What went wrong while shaping with this computer's fonts.
pub fn draw(doc: &mut Doc, text: &str, style: &Style, frame: &Frame) -> Result<Shown, String> {
    let text = text.replace("\r\n", "\n").replace('\r', "\n");
    let text = if frame.lines { text } else { text.replace('\n', " ") };
    if text.chars().all(|c| c == '\n' || style.font.encode(c.encode_utf8(&mut [0; 4])).is_some()) {
        return Ok(simple(&text, style, frame));
    }
    shaped(doc, &text, style, frame)
}

fn simple(text: &str, style: &Style, frame: &Frame) -> Shown {
    let font = &style.font;
    let inner = frame.width - 2.0 * frame.pad;
    let size = fit(style, frame, |size| {
        if frame.lines { (0.0, wrap(font, text, size, inner).len() as f64 * size * LINE) } else { (font.measure(text) * size, size) }
    });
    let mut out = Vec::new();
    out.extend_from_slice(b"q ");
    for v in [frame.pad.min(1.0), frame.pad.min(1.0), frame.width - 2.0 * frame.pad.min(1.0), frame.height - 2.0 * frame.pad.min(1.0)] {
        number(v, &mut out);
    }
    out.extend_from_slice(b"re W n BT ");
    out.extend_from_slice(&style.ink);
    out.push(b' ');
    Obj::from(style.name.as_str()).write(&mut out);
    out.push(b' ');
    number(size, &mut out);
    out.extend_from_slice(b"Tf ");
    let mut from = (0.0, 0.0);
    let mut put = |x: f64, y: f64, text: &str| {
        number(x - from.0, &mut out);
        number(y - from.1, &mut out);
        out.extend_from_slice(b"Td ");
        from = (x, y);
        Obj::Str(font.encode(text).unwrap_or_default()).write(&mut out);
        out.extend_from_slice(b" Tj ");
    };
    let start = |width: f64| match style.align {
        Align::Left => frame.pad,
        Align::Center => (frame.width - width) / 2.0,
        Align::Right => frame.width - frame.pad - width,
    };
    let middle = middle(frame.height, size);
    if let Some(cells) = frame.cells.filter(|n| *n > 0) {
        let cell = frame.width / cells as f64;
        let count = text.chars().count().min(cells);
        let first = match style.align {
            Align::Left => 0,
            Align::Center => (cells - count) / 2,
            Align::Right => cells - count,
        };
        for (i, c) in text.chars().take(cells).enumerate() {
            let one = c.to_string();
            put((first + i) as f64 * cell + (cell - font.measure(&one) * size) / 2.0, middle, &one);
        }
    } else if frame.lines {
        let mut y = frame.height - frame.pad - size * 0.93;
        for line in wrap(font, text, size, inner) {
            let line = line.trim_end();
            put(start(font.measure(line) * size), y, line);
            y -= size * LINE;
        }
    } else {
        put(start(font.measure(text) * size), middle, text);
    }
    out.extend_from_slice(b"ET Q");
    let fonts = Dict::new().with(&style.name, style.resource.clone());
    Shown { content: out, resources: Dict::new().with("Font", fonts), size }
}

/// The width and height of lines of words at their own size.
#[must_use]
pub fn measure(text: &str, style: &Style) -> (f64, f64) {
    let lines = || text.split('\n');
    if lines().all(|l| style.font.encode(l).is_some()) {
        let wide = lines().map(|l| style.font.measure(l)).fold(0.0, f64::max);
        return (wide * style.size, lines().count() as f64 * style.size * LINE);
    }
    let units = f64::from(pango::SCALE);
    let Ok(surface) = cairo::PdfSurface::for_stream(10.0, 10.0, Vec::<u8>::new()) else { return (0.0, 0.0) };
    let Ok(cr) = cairo::Context::new(&surface) else { return (0.0, 0.0) };
    let layout = pangocairo::functions::create_layout(&cr);
    layout.set_font_description(Some(&description(&style.font.face, style.size)));
    layout.set_text(text);
    let (_, logical) = layout.extents();
    // A line wraps when it is as wide as the box to the last unit.
    (f64::from(logical.width()) / units + 0.5, f64::from(logical.height()) / units)
}

/// The baseline that puts capitals in the middle, with room for what hangs below.
fn middle(height: f64, size: f64) -> f64 {
    ((height - CAP * size) / 2.0).max((DESCENT * size).min(height - CAP * size))
}

fn description(face: &Face, size: f64) -> pango::FontDescription {
    let mut d = pango::FontDescription::new();
    let generic = match face.kind() {
        Kind::Sans => "sans-serif",
        Kind::Serif => "serif",
        Kind::Mono => "monospace",
    };
    d.set_family(&format!("{},{generic}", face.family));
    if face.bold {
        d.set_weight(pango::Weight::Bold);
    }
    if face.italic {
        d.set_style(pango::Style::Italic);
    }
    d.set_absolute_size(size * f64::from(pango::SCALE));
    d
}

fn shaped(doc: &mut Doc, text: &str, style: &Style, frame: &Frame) -> Result<Shown, String> {
    let fail = |e: cairo::Error| e.to_string();
    let units = f64::from(pango::SCALE);
    let surface = cairo::PdfSurface::for_stream(frame.width, frame.height, Vec::<u8>::new()).map_err(fail)?;
    let cr = cairo::Context::new(&surface).map_err(fail)?;
    let layout = pangocairo::functions::create_layout(&cr);
    let inner = frame.width - 2.0 * frame.pad;
    layout.set_text(text);
    #[allow(clippy::cast_possible_truncation)]
    if frame.lines {
        layout.set_width((inner * units) as i32);
        layout.set_wrap(pango::WrapMode::WordChar);
        layout.set_alignment(match style.align {
            Align::Left => pango::Alignment::Left,
            Align::Center => pango::Alignment::Center,
            Align::Right => pango::Alignment::Right,
        });
    }
    let extents = |size: f64| {
        layout.set_font_description(Some(&description(&style.font.face, size)));
        let (_, logical) = layout.extents();
        (f64::from(logical.width()) / units, f64::from(logical.height()) / units)
    };
    let size = if style.size > 0.0 || frame.lines {
        fit(style, frame, extents)
    } else {
        // Letters with marks above and below take more of the height than Latin ones.
        let (w, h) = extents(100.0);
        let tall = frame.height / (h / 100.0);
        (if frame.cells.is_none() && w > 0.0 { tall.min(inner / (w / 100.0)) } else { tall }).max(SMALLEST)
    };
    let (width, height) = extents(size);
    let [r, g, b] = style.rgb;
    cr.set_source_rgb(r, g, b);
    if let Some(cells) = frame.cells.filter(|n| *n > 0) {
        let cell = frame.width / cells as f64;
        let letters = clusters(text);
        let count = letters.len().min(cells);
        let first = match style.align {
            Align::Left => 0,
            Align::Center => (cells - count) / 2,
            Align::Right => cells - count,
        };
        for (i, letter) in letters.iter().take(cells).enumerate() {
            layout.set_text(letter);
            let (_, logical) = layout.extents();
            cr.move_to((first + i) as f64 * cell + (cell - f64::from(logical.width()) / units) / 2.0, (frame.height - height) / 2.0);
            pangocairo::functions::show_layout(&cr, &layout);
        }
    } else {
        let x = match style.align {
            _ if frame.lines => frame.pad,
            Align::Left => frame.pad,
            Align::Center => (frame.width - width) / 2.0,
            Align::Right => frame.width - frame.pad - width,
        };
        cr.move_to(x, if frame.lines { frame.pad } else { (frame.height - height) / 2.0 });
        pangocairo::functions::show_layout(&cr, &layout);
    }
    cr.show_page().map_err(fail)?;
    drop(layout);
    drop(cr);
    let bytes = surface.finish_output_stream().map_err(|e| e.error.to_string())?;
    let bytes = *bytes.downcast::<Vec<u8>>().map_err(|_| "no bytes".to_owned())?;
    let form = page_as_form(doc, bytes)?;
    let resources = Dict::new().with("XObject", Dict::new().with("Text", form));
    Ok(Shown { content: b"q /Text Do Q".to_vec(), resources, size })
}

/// The letters of a text as a reader counts them: a Nepali syllable with its marks is one.
fn clusters(text: &str) -> Vec<&str> {
    unicode_segmentation::UnicodeSegmentation::graphemes(text, true).collect()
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
