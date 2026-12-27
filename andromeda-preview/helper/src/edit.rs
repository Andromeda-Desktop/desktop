//! Changes to an open PDF: marks, forms, undo and saving. The engine (`andromeda-pdf`) makes them and poppler draws the
//! result: after each edit it opens the document again from memory. Bodies come in a sealed memfd; every place is in
//! points from the top left of the page (the window's system).

use crate::decode::{Pdf, push_rect, sealed};
use crate::remarks::kind as kind_of;
use crate::proto::{
    ERR_BAD_REQUEST, ERR_DECODE, ERR_RANGE, ERR_READ_ONLY, ERR_TOO_LARGE, ERR_VALUE, Msg, OP_ANNOT_TEXT_REPLY,
    OP_EDIT_REPLY, OP_FIELDS_REPLY, OP_MARKS_REPLY, OP_SAVED, OP_TYPE_REPLY,
};
use andromeda_pdf::doc::Doc;
use andromeda_pdf::form::{self, Refused};
use andromeda_pdf::marks::{self, Kind, New, Picture};
use andromeda_pdf::near::{self, Type};
use andromeda_pdf::qpdf::{Protect, Write as How};
use andromeda_pdf::text::Align;
use rustix::fd::OwnedFd;
use std::io::Write;

/// The widest pen, in points.
const MAX_PEN: f64 = 40.0;
/// Body size cap: a signature image of 2048 x 1024 BGRA plus headers.
const MAX_BODY: u64 = 9 << 20;
const MAX_RECTS: usize = 4096;
const MAX_STROKES: usize = 256;
const MAX_POINTS: usize = 8192;
const MAX_STAMP_SIDE: u32 = 2048;
/// What a mark says and who made it are cut at these many bytes.
const MAX_TEXT: usize = 1 << 16;
const MAX_AUTHOR: usize = 256;
const MAX_FAMILY: usize = 512;

pub(crate) struct Reader<'a> {
    pub(crate) bytes: &'a [u8],
}

impl Reader<'_> {
    pub(crate) fn u32(&mut self) -> Result<u32, u32> {
        let (head, rest) = self.bytes.split_first_chunk::<4>().ok_or(ERR_BAD_REQUEST)?;
        self.bytes = rest;
        Ok(u32::from_le_bytes(*head))
    }

    pub(crate) fn f64(&mut self) -> Result<f64, u32> {
        let v = f64::from(f32::from_bits(self.u32()?));
        if v.is_finite() { Ok(v) } else { Err(ERR_BAD_REQUEST) }
    }

    /// Two corners, in any order.
    pub(crate) fn area(&mut self) -> Result<[f64; 4], u32> {
        let (x0, y0, x1, y1) = (self.f64()?, self.f64()?, self.f64()?, self.f64()?);
        Ok([x0.min(x1), y0.min(y1), x0.max(x1), y0.max(y1)])
    }

    pub(crate) fn take(&mut self, n: usize) -> Result<&[u8], u32> {
        if n > self.bytes.len() {
            return Err(ERR_BAD_REQUEST);
        }
        let (head, rest) = self.bytes.split_at(n);
        self.bytes = rest;
        Ok(head)
    }

    /// How words look, as `write_type` puts it.
    pub(crate) fn look(&mut self) -> Result<Type, u32> {
        let size = self.f64()?;
        let (rgb, font, flags) = (self.u32()?, self.u32()?, self.u32()?);
        let long = self.u32()? as usize;
        let family = std::str::from_utf8(self.take(long)?).map_err(|_| ERR_BAD_REQUEST)?.to_owned();
        if !(1.0..=400.0).contains(&size) || long > MAX_FAMILY {
            return Err(ERR_BAD_REQUEST);
        }
        Ok(Type { font, family, bold: flags & 1 != 0, italic: flags & 2 != 0, size, rgb })
    }

    /// u32 bytes of a name, and the name.
    pub(crate) fn name(&mut self) -> Result<String, u32> {
        let long = self.u32()? as usize;
        if long > MAX_AUTHOR {
            return Err(ERR_BAD_REQUEST);
        }
        std::str::from_utf8(self.take(long)?).map(str::to_owned).map_err(|_| ERR_BAD_REQUEST)
    }

    /// From where to where, in that order.
    pub(crate) fn ends(&mut self) -> Result<[f64; 4], u32> {
        Ok([self.f64()?, self.f64()?, self.f64()?, self.f64()?])
    }

    pub(crate) fn text(&self) -> Result<&str, u32> {
        std::str::from_utf8(self.bytes).map_err(|_| ERR_BAD_REQUEST)
    }
}

/// All bytes of a file someone else may hold too.
pub(crate) fn read_all(file: &std::fs::File, most: u64) -> Result<Vec<u8>, u32> {
    use std::os::unix::fs::FileExt;
    // fstat, not File::metadata: that uses statx, which the document sandbox does not allow.
    let len = u64::try_from(rustix::fs::fstat(file).map_err(|_| ERR_BAD_REQUEST)?.st_size).map_err(|_| ERR_BAD_REQUEST)?;
    if len > most {
        return Err(ERR_TOO_LARGE);
    }
    // From offset 0 whatever the file offset is: it is shared with the other copies of the fd.
    let mut out = vec![0; usize::try_from(len).map_err(|_| ERR_TOO_LARGE)?];
    file.read_exact_at(&mut out, 0).map_err(|_| ERR_BAD_REQUEST)?;
    Ok(out)
}

pub(crate) fn read_body(fd: Option<OwnedFd>) -> Result<Vec<u8>, u32> {
    read_all(&std::fs::File::from(fd.ok_or(ERR_BAD_REQUEST)?), MAX_BODY)
}

/// A body that holds a photo.
pub(crate) fn read_large(fd: Option<OwnedFd>) -> Result<Vec<u8>, u32> {
    read_all(&std::fs::File::from(fd.ok_or(ERR_BAD_REQUEST)?), 72 << 20)
}

/// A premultiplied BGRA picture (cairo's) as the engine takes it.
pub(crate) fn picture(width: u32, height: u32, pixels: &[u8]) -> Picture {
    let mut out = Picture { width, height, rgb: Vec::with_capacity(pixels.len() / 4 * 3), alpha: Vec::with_capacity(pixels.len() / 4) };
    for p in pixels.as_chunks::<4>().0 {
        let a = u32::from(p[3]);
        let straight = |v: u8| u8::try_from((u32::from(v) * 255 + a / 2).checked_div(a).unwrap_or(0).min(255)).unwrap_or(255);
        out.rgb.extend([straight(p[2]), straight(p[1]), straight(p[0])]);
        out.alpha.push(p[3]);
    }
    out
}

fn cut(mut s: String, most: usize) -> String {
    s.truncate(s.floor_char_boundary(most));
    s
}

pub(crate) fn write_type(out: &mut Vec<u8>, kind: &Type) {
    let family = cut(kind.family.clone(), MAX_FAMILY);
    #[allow(clippy::cast_possible_truncation)]
    out.extend_from_slice(&(kind.size as f32).to_le_bytes());
    for v in [kind.rgb, kind.font, u32::from(kind.bold) | u32::from(kind.italic) << 1, len(&family)] {
        out.extend_from_slice(&v.to_le_bytes());
    }
    out.extend_from_slice(family.as_bytes());
}

pub(crate) fn len(s: &str) -> u32 {
    u32::try_from(s.len()).unwrap_or(0)
}

impl Pdf {
    /// Draws from what the engine holds now, and says what an edit did: `pages` changed, and the mark or field `id`.
    pub(crate) fn edited(&mut self, pages: &[u32], id: u32) -> Result<(Msg, Option<OwnedFd>), u32> {
        self.reload()?;
        self.flow = andromeda_pdf::flow::Flow::default();
        let was = self.moved()?;
        if was.is_empty() {
            for page in pages {
                self.photos.remove(page);
            }
        } else {
            self.photos.clear();
        }
        let depth = u32::try_from(self.engine()?.edits()).unwrap_or(u32::MAX);
        let (count, all) = (u32::try_from(pages.len()).unwrap_or(0), u32::try_from(was.len()).unwrap_or(0));
        let bytes: Vec<u8> = pages.iter().chain(&was).flat_map(|p| p.to_le_bytes()).collect();
        let fd = if bytes.is_empty() { None } else { Some(sealed("preview-edit", &bytes)?) };
        Ok((Msg::new(OP_EDIT_REPLY, count, id, depth, all), fd))
    }

    /// Adds one mark to page `index`; the reply's b is its id.
    ///
    /// # Errors
    /// `ERR_RANGE` for a page past the end, `ERR_BAD_REQUEST` for a malformed body, `ERR_DECODE` when the document
    /// does not take it.
    pub fn annotate(&mut self, index: u32, kind: u32, rgb: u32, fd: Option<OwnedFd>) -> Result<(Msg, Option<OwnedFd>), u32> {
        self.page(index)?;
        let body = read_body(fd)?;
        let mut r = Reader { bytes: &body };
        let (lines, strokes, stamp, look);
        let mut author = String::new();
        let kind = kind_of(kind).ok_or(ERR_BAD_REQUEST)?;
        // The whole body is read before the document changes.
        let new = if kind.on_words() {
            let n = r.u32()? as usize;
            if n == 0 || n > MAX_RECTS {
                return Err(ERR_BAD_REQUEST);
            }
            lines = (0..n).map(|_| r.area()).collect::<Result<Vec<_>, _>>()?;
            New::Words(kind, &lines)
        } else if kind.shape() {
            let ends = r.ends()?;
            New::Shape(kind, ends, pen(&mut r)?)
        } else if kind == Kind::Note {
            let at = (r.f64()?, r.f64()?);
            author = r.name()?;
            New::Note(at, r.text()?)
        } else if kind == Kind::Ink {
            let wide = pen(&mut r)?;
            let n = r.u32()? as usize;
            if n == 0 || n > MAX_STROKES {
                return Err(ERR_BAD_REQUEST);
            }
            let mut all = Vec::with_capacity(n);
            for _ in 0..n {
                let n = r.u32()? as usize;
                if n == 0 || n > MAX_POINTS {
                    return Err(ERR_BAD_REQUEST);
                }
                all.push((0..n).map(|_| Ok((r.f64()?, r.f64()?))).collect::<Result<Vec<_>, u32>>()?);
            }
            strokes = all;
            New::Ink(&strokes, wide)
        } else if kind == Kind::Stamp {
            let area = r.area()?;
            let (w, h) = (r.u32()?, r.u32()?);
            if w == 0 || h == 0 || w > MAX_STAMP_SIDE || h > MAX_STAMP_SIDE {
                return Err(ERR_BAD_REQUEST);
            }
            stamp = picture(w, h, r.take(w as usize * h as usize * 4)?);
            New::Stamp(area, &stamp)
        } else if kind == Kind::Text {
            let at = (r.f64()?, r.f64()?);
            look = r.look()?;
            let text = r.text()?;
            if text.trim().is_empty() {
                return Err(ERR_BAD_REQUEST);
            }
            New::Text(at, text, &look)
        } else {
            return Err(ERR_BAD_REQUEST);
        };
        let id = marks::add_by(self.engine()?, index, &new, rgb, &author).map_err(|_| ERR_DECODE)?;
        self.edited(&[index], id)
    }

    /// Takes a mark away; undo brings all of it back.
    ///
    /// # Errors
    /// `ERR_RANGE` for an unknown id.
    pub fn remove_annot(&mut self, id: u32) -> Result<(Msg, Option<OwnedFd>), u32> {
        let page = marks::remove(self.engine()?, id).ok_or(ERR_RANGE)?;
        self.edited(&[page], id)
    }

    /// Gives a mark another colour.
    ///
    /// # Errors
    /// `ERR_RANGE` for an unknown id.
    pub fn color_annot(&mut self, id: u32, rgb: u32) -> Result<(Msg, Option<OwnedFd>), u32> {
        let page = marks::recolor(self.engine()?, id, rgb).map_err(|_| ERR_RANGE)?;
        self.edited(&[page], id)
    }

    /// How words typed at the point `at` (2 f32) of page `index` are to look, and the line they stand on.
    ///
    /// # Errors
    /// `ERR_RANGE` for a page past the end, `ERR_BAD_REQUEST` for a malformed point.
    pub fn type_at(&mut self, index: u32, at: &[u8]) -> Result<(Msg, Option<OwnedFd>), u32> {
        let mut r = Reader { bytes: at };
        let (x, y) = (r.f64()?, r.f64()?);
        let doc = self.engine()?;
        let page = *doc.pages().get(index as usize).ok_or(ERR_RANGE)?;
        let (kind, line) = near::near(doc, &page, x, y);
        #[allow(clippy::cast_possible_truncation)]
        let mut out = line.map_or(f32::NAN, |y| y as f32).to_le_bytes().to_vec();
        write_type(&mut out, &kind);
        Ok((Msg::new(OP_TYPE_REPLY, index, 0, 0, 0), Some(sealed("preview-type", &out)?)))
    }

    /// Gives a mark the UTF-8 text of the body, typed words after another look when it has one (`typed`); the reply's b is
    /// the mark's id from then on. Without a text a mark that is no note says nothing any more.
    ///
    /// # Errors
    /// `ERR_BAD_REQUEST` when typed words have no letters, `ERR_RANGE` for an unknown mark or a note without words.
    pub fn rewrite_annot(&mut self, id: u32, typed: bool, fd: Option<OwnedFd>) -> Result<(Msg, Option<OwnedFd>), u32> {
        let body = read_body(fd)?;
        let mut r = Reader { bytes: &body };
        let look = if typed { Some(r.look()?) } else { None };
        let text = r.text().ok().filter(|t| !typed || !t.trim().is_empty()).ok_or(ERR_BAD_REQUEST)?;
        let (page, id) = marks::rewrite(self.engine()?, id, text, look.as_ref()).map_err(|_| ERR_RANGE)?;
        self.edited(&[page], id)
    }

    /// Moves a mark to the box in `area` (4 f32).
    ///
    /// # Errors
    /// `ERR_RANGE` for an unknown id, `ERR_BAD_REQUEST` for a malformed box.
    pub fn place_annot(&mut self, id: u32, area: &[u8]) -> Result<(Msg, Option<OwnedFd>), u32> {
        let area = Reader { bytes: area }.area()?;
        let page = marks::place(self.engine()?, id, area).ok_or(ERR_RANGE)?;
        self.edited(&[page], id)
    }

    pub(crate) fn any_marks(&self) -> bool {
        const LOOK: u32 = 1000;
        (0..u32::try_from(self.doc.n_pages()).unwrap_or(0).min(LOOK)).any(|i| self.page(i).is_ok_and(|p| p.annot_mapping().iter().any(marked)))
    }

    /// The marks a person made on page `index`, bottom first, each with the id the other calls take. Hidden and locked
    /// ones are left out.
    ///
    /// # Errors
    /// `ERR_RANGE` for a page past the end, `ERR_DECODE` when the reply cannot be written.
    pub fn marks(&mut self, index: u32) -> Result<(Msg, Option<OwnedFd>), u32> {
        // Most pages have none, and then the engine need not read the file.
        if !self.page(index)?.annot_mapping().iter().any(marked) {
            return Ok((Msg::new(OP_MARKS_REPLY, index, 0, 0, 0), None));
        }
        let mut out = Vec::new();
        let mut count = 0;
        for mark in marks::list(self.engine()?, index) {
            let [x0, y0, x1, y1] = mark.area;
            push_rect(&mut out, x0, y0, x1, y1);
            for v in [mark.id, mark.kind as u32, mark.rgb] {
                out.extend_from_slice(&v.to_le_bytes());
            }
            let [x0, y0, x1, y1] = mark.ends.unwrap_or_default();
            push_rect(&mut out, x0, y0, x1, y1);
            #[allow(clippy::cast_possible_truncation)]
            out.extend_from_slice(&(mark.pen as f32).to_le_bytes());
            count += 1;
        }
        let fd = if count > 0 { Some(sealed("preview-marks", &out)?) } else { None };
        Ok((Msg::new(OP_MARKS_REPLY, index, count, 0, 0), fd))
    }

    /// What a mark says, and the name of who made it when the file has one.
    ///
    /// # Errors
    /// `ERR_RANGE` for an unknown id, `ERR_DECODE` when the reply cannot be written.
    pub fn annot_text(&mut self, id: u32) -> Result<(Msg, Option<OwnedFd>), u32> {
        let (text, author) = marks::words(self.engine()?, id).ok_or(ERR_RANGE)?;
        let (text, author) = (cut(text, MAX_TEXT), cut(author, MAX_AUTHOR));
        let mut look = Vec::new();
        if let Some((kind, baseline)) = marks::typed(self.engine()?, id) {
            #[allow(clippy::cast_possible_truncation)]
            look.extend_from_slice(&(baseline as f32).to_le_bytes());
            write_type(&mut look, &kind);
        }
        let reply = Msg::new(OP_ANNOT_TEXT_REPLY, len(&text), len(&author), u32::try_from(look.len()).unwrap_or(0), 0);
        let all = [text.as_bytes(), author.as_bytes(), &look].concat();
        let fd = if all.is_empty() { None } else { Some(sealed("preview-annot-text", &all)?) };
        Ok((reply, fd))
    }

    /// Everything that can be filled in, in the layout of `OP_FIELDS_REPLY`.
    ///
    /// # Errors
    /// `ERR_DECODE` when the reply cannot be written.
    pub fn fields(&mut self) -> Result<(Msg, Option<OwnedFd>), u32> {
        if !self.has_form() {
            return listed(&[], 0);
        }
        listed(&form::fields(self.engine()?), 0)
    }

    /// Fills in the box `id` with the UTF-8 text of the body.
    ///
    /// # Errors
    /// `ERR_RANGE` for an unknown id, `ERR_READ_ONLY`, `ERR_VALUE` when the form wants something else, `ERR_DECODE`.
    pub fn fill(&mut self, id: u32, fd: Option<OwnedFd>) -> Result<(Msg, Option<OwnedFd>), u32> {
        let body = if fd.is_some() { read_body(fd)? } else { Vec::new() };
        let value = std::str::from_utf8(&body).map_err(|_| ERR_BAD_REQUEST)?;
        let pages = form::fill(self.engine()?, id, value).map_err(|e| refused(&e))?;
        self.edited(&pages, id)
    }

    /// Empties the form.
    ///
    /// # Errors
    /// `ERR_DECODE` when a box could not be drawn.
    pub fn clear_form(&mut self) -> Result<(Msg, Option<OwnedFd>), u32> {
        let pages = form::clear(self.engine()?).map_err(|e| refused(&e))?;
        self.edited(&pages, 0)
    }

    /// Takes the last edit back, or does it again.
    ///
    /// # Errors
    /// `ERR_RANGE` when there is none.
    pub fn step(&mut self, back: bool) -> Result<(Msg, Option<OwnedFd>), u32> {
        let doc = self.engine()?;
        let mut pages = if back { doc.undo() } else { doc.redo() }.ok_or(ERR_RANGE)?;
        let count = u32::try_from(doc.pages().len()).unwrap_or(0);
        if self.known.len() != count as usize {
            // The edit named the pages of the other state: from the first of them on all may have moved.
            pages = (pages.iter().min().copied().unwrap_or(0)..count).collect();
        }
        self.edited(&pages, 0)
    }

    /// Writes the document with its changes to `fd`, a file the window opened for writing. `open`: without the lock it
    /// came with.
    ///
    /// # Errors
    /// `ERR_BAD_REQUEST` without an fd, `ERR_DECODE` when it cannot be written.
    pub fn save(&mut self, open: bool, fd: Option<OwnedFd>) -> Result<Msg, u32> {
        let mut out = std::fs::File::from(fd.ok_or(ERR_BAD_REQUEST)?);
        let bytes = self.engine()?.save(&How { protect: if open { Protect::Open } else { Protect::Keep }, ..How::default() }).map_err(|_| ERR_DECODE)?;
        out.write_all(&bytes).map_err(|_| ERR_DECODE)?;
        Ok(Msg::new(OP_SAVED, 0, 0, 0, 0))
    }
}

/// Fields in the layout of `OP_FIELDS_REPLY`, `about` its c.
pub(crate) fn listed(fields: &[form::Field], about: u32) -> Result<(Msg, Option<OwnedFd>), u32> {
    if fields.is_empty() {
        return Ok((Msg::new(OP_FIELDS_REPLY, 0, 0, about, 0), None));
    }
    let mut out = Vec::new();
        let mut texts = Vec::new();
        for f in fields {
            let [x0, y0, x1, y1] = f.area;
            push_rect(&mut out, x0, y0, x1, y1);
            #[allow(clippy::cast_possible_truncation)]
            out.extend_from_slice(&(f.size as f32).to_le_bytes());
            let align = match f.align {
                Align::Left => 0,
                Align::Center => 1,
                Align::Right => 2,
            };
            let face = f.face.kind() as u32 | u32::from(f.face.bold) << 8 | u32::from(f.face.italic) << 9;
            let (value, label) = (cut(f.value.clone(), MAX_TEXT), cut(f.label.clone(), MAX_AUTHOR));
            let options = f.options.join("\n");
            let family = cut(f.family.clone(), MAX_FAMILY);
            for v in [
                f.id, f.group, f.page, f.kind as u32, f.flags, f.rgb, align, face, f.longest, len(&value), len(&label), len(&options),
                len(&family),
            ] {
                out.extend_from_slice(&v.to_le_bytes());
            }
            for t in [&value, &label, &options, &family] {
                texts.extend_from_slice(t.as_bytes());
            }
        }
        out.extend(texts);
        let count = u32::try_from(fields.len()).unwrap_or(0);
        Ok((Msg::new(OP_FIELDS_REPLY, 0, count, about, 0), Some(sealed("preview-fields", &out)?)))
    }

/// A mark, and not a link, a form field or the window of another mark's words.
#[allow(unsafe_code)]
fn marked(mapping: &poppler::AnnotMapping) -> bool {
    use glib::translate::ToGlibPtr;
    use poppler::ffi;
    let raw: *const ffi::PopplerAnnotMapping = mapping.to_glib_none().0;
    // SAFETY: `mapping` owns a valid PopplerAnnotMapping with a live annotation; the call only reads it.
    let kind = unsafe { ffi::poppler_annot_get_annot_type((*raw).annot) };
    !matches!(kind, ffi::POPPLER_ANNOT_LINK | ffi::POPPLER_ANNOT_WIDGET | ffi::POPPLER_ANNOT_POPUP)
}

pub(crate) fn pen(r: &mut Reader<'_>) -> Result<f64, u32> {
    let wide = r.f64()?;
    if (0.1..=MAX_PEN).contains(&wide) { Ok(wide) } else { Err(ERR_BAD_REQUEST) }
}

pub(crate) fn refused(e: &Refused) -> u32 {
    match e {
        Refused::Unknown => ERR_RANGE,
        Refused::ReadOnly => ERR_READ_ONLY,
        Refused::Value => ERR_VALUE,
        Refused::Failed(_) => ERR_DECODE,
    }
}

/// Past this the engine and poppler do not fit in the sandbox's memory.
const MOST: u64 = 640 << 20;

/// All of a file that pages come from.
pub(crate) fn read_other(fd: Option<OwnedFd>) -> Result<Vec<u8>, u32> {
    read_all(&std::fs::File::from(fd.ok_or(ERR_BAD_REQUEST)?), MOST)
}

/// The document behind a file, for the first change to it. It must have the pages poppler sees, or a mark would land on
/// another one.
pub(crate) fn open_engine(file: &std::fs::File, password: &[u8], pages: i32) -> Result<Doc, u32> {
    let doc = Doc::open(read_all(file, MOST)?, password).map_err(|_| ERR_DECODE)?;
    if usize::try_from(pages).ok() == Some(doc.pages().len()) { Ok(doc) } else { Err(ERR_DECODE) }
}
