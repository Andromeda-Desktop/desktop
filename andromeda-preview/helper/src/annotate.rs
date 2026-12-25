//! PDF annotations made in the Viewer (P6): highlight, note, ink and signature stamp, kept in the open document
//! until `save` writes it to an fd the window opened. Bodies come in a sealed memfd; all coordinates are points
//! with the origin at the top left of the page (the window's system), flipped here to PDF space.
//! Marks that were in the file already get an id with `marks`; taking one away hides it, so bringing it back returns
//! all of it, and only a save drops it.

use crate::decode::{Pdf, push_rect, sealed};
use crate::proto::{ERR_BAD_REQUEST, ERR_DECODE, ERR_RANGE, ERR_TOO_LARGE, Msg, OP_ANNOT_REPLY, OP_ANNOT_TEXT_REPLY, OP_MARKS_REPLY, OP_SAVED};
use glib::object::Cast;
use glib::translate::{FromGlibPtrFull, FromGlibPtrNone, ToGlibPtr};
use poppler::ffi;
use rustix::fd::{IntoRawFd, OwnedFd};
use std::ffi::CString;

#[allow(unsafe_code)]
unsafe extern "C" {
    fn fflush(stream: *mut std::ffi::c_void) -> std::ffi::c_int;
}

pub const ANNOT_HIGHLIGHT: u32 = 1;
pub const ANNOT_NOTE: u32 = 2;
pub const ANNOT_INK: u32 = 3;
/// Ink stroke width in points; the viewer draws its live stroke (kInkWidth) at the same width.
const INK_WIDTH: f64 = 2.0;
pub const ANNOT_STAMP: u32 = 4;
/// A mark another app made: a line, a shape, a text box, text underlined or struck out.
pub const ANNOT_OTHER: u32 = 5;

/// Body size cap: a signature image of 2048 x 1024 BGRA plus headers.
const MAX_BODY: u64 = 9 << 20;
const MAX_RECTS: usize = 4096;
const MAX_STROKES: usize = 256;
const MAX_POINTS: usize = 8192;
const MAX_STAMP_SIDE: u32 = 2048;
/// What a mark says and who made it are cut at these many bytes.
const MAX_TEXT: usize = 1 << 16;
const MAX_AUTHOR: usize = 256;
/// The marks one page reports: each is matched against the kept ones.
const MAX_MARKS: usize = 1024;

enum Parsed {
    Highlight(ffi::PopplerRectangle, Vec<ffi::PopplerQuadrilateral>),
    Note(ffi::PopplerRectangle, CString),
    Ink(ffi::PopplerRectangle, Vec<Vec<ffi::PopplerPoint>>),
    Stamp(ffi::PopplerRectangle, cairo::ImageSurface),
}

struct Reader<'a> {
    bytes: &'a [u8],
}

impl Reader<'_> {
    fn u32(&mut self) -> Result<u32, u32> {
        let (head, rest) = self.bytes.split_first_chunk::<4>().ok_or(ERR_BAD_REQUEST)?;
        self.bytes = rest;
        Ok(u32::from_le_bytes(*head))
    }

    fn f64(&mut self) -> Result<f64, u32> {
        let v = f64::from(f32::from_bits(self.u32()?));
        if v.is_finite() { Ok(v) } else { Err(ERR_BAD_REQUEST) }
    }

    fn take(&mut self, n: usize) -> Result<&[u8], u32> {
        if n > self.bytes.len() {
            return Err(ERR_BAD_REQUEST);
        }
        let (head, rest) = self.bytes.split_at(n);
        self.bytes = rest;
        Ok(head)
    }
}

fn read_body(fd: Option<OwnedFd>) -> Result<Vec<u8>, u32> {
    use std::os::unix::fs::FileExt;
    let fd = fd.ok_or(ERR_BAD_REQUEST)?;
    // fstat, not File::metadata: that uses statx, which the document sandbox does not allow.
    let len = u64::try_from(rustix::fs::fstat(&fd).map_err(|_| ERR_BAD_REQUEST)?.st_size).map_err(|_| ERR_BAD_REQUEST)?;
    let file = std::fs::File::from(fd);
    if len > MAX_BODY {
        return Err(ERR_TOO_LARGE);
    }
    // From offset 0 whatever the sender's file offset is: the offset is shared with the sender's copy of the fd.
    let mut out = vec![0; usize::try_from(len).map_err(|_| ERR_TOO_LARGE)?];
    file.read_exact_at(&mut out, 0).map_err(|_| ERR_BAD_REQUEST)?;
    Ok(out)
}

fn color(rgb: u32) -> ffi::PopplerColor {
    // 8-bit channels to poppler's 16-bit ones.
    let c = |shift: u32| u16::try_from((rgb >> shift) & 0xff).unwrap_or(0) * 257;
    ffi::PopplerColor { red: c(16), green: c(8), blue: c(0) }
}

/// Which mark an annotation is; `None` for links, form fields, pop-ups and other parts of the file itself.
#[allow(unsafe_code)]
fn kind_of(annot: &poppler::Annot) -> Option<u32> {
    // SAFETY: the annot is alive; the call only reads it.
    match unsafe { ffi::poppler_annot_get_annot_type(annot.to_glib_none().0) } {
        ffi::POPPLER_ANNOT_HIGHLIGHT => Some(ANNOT_HIGHLIGHT),
        ffi::POPPLER_ANNOT_TEXT => Some(ANNOT_NOTE),
        ffi::POPPLER_ANNOT_INK => Some(ANNOT_INK),
        ffi::POPPLER_ANNOT_STAMP => Some(ANNOT_STAMP),
        ffi::POPPLER_ANNOT_UNDERLINE
        | ffi::POPPLER_ANNOT_SQUIGGLY
        | ffi::POPPLER_ANNOT_STRIKE_OUT
        | ffi::POPPLER_ANNOT_FREE_TEXT
        | ffi::POPPLER_ANNOT_LINE
        | ffi::POPPLER_ANNOT_SQUARE
        | ffi::POPPLER_ANNOT_CIRCLE
        | ffi::POPPLER_ANNOT_POLYGON
        | ffi::POPPLER_ANNOT_POLY_LINE => Some(ANNOT_OTHER),
        _ => None,
    }
}

#[allow(unsafe_code)]
fn flags_of(annot: &poppler::Annot) -> ffi::PopplerAnnotFlag {
    // SAFETY: the annot is alive; the call only reads it.
    unsafe { ffi::poppler_annot_get_flags(annot.to_glib_none().0) }
}

/// What tells two annotations of one page apart: the kind and the exact box. poppler wraps an annotation in a new
/// object each time the page lists it, so the objects cannot be compared.
#[allow(unsafe_code)]
fn key_of(annot: &poppler::Annot) -> (Option<u32>, [u64; 4]) {
    let mut r = ffi::PopplerRectangle { x1: 0.0, y1: 0.0, x2: 0.0, y2: 0.0 };
    // SAFETY: the annot is alive; poppler fills the rectangle.
    unsafe { ffi::poppler_annot_get_rectangle(annot.to_glib_none().0, &raw mut r) };
    (kind_of(annot), [r.x1, r.y1, r.x2, r.y2].map(f64::to_bits))
}

/// 0xRRGGBB; black for an annotation without a colour.
#[allow(unsafe_code)]
fn rgb_of(annot: &poppler::Annot) -> u32 {
    // SAFETY: the annot is alive; poppler returns a new colour to free, or null.
    unsafe {
        let c = ffi::poppler_annot_get_color(annot.to_glib_none().0);
        if c.is_null() {
            return 0;
        }
        // To the nearest: poppler gives 0xd4 back a hair under 0xd4d4.
        let byte = |v: u16| (u32::from(v) + 128) / 257;
        let rgb = (byte((*c).red) << 16) | (byte((*c).green) << 8) | byte((*c).blue);
        glib::ffi::g_free(c.cast());
        rgb
    }
}

impl Pdf {
    /// Adds one annotation to page `index`; the reply's b is its id for `remove`.
    ///
    /// # Errors
    /// `ERR_RANGE` for a page past the end, `ERR_BAD_REQUEST` for a malformed body, `ERR_DECODE` when poppler
    /// refuses the annotation.
    #[allow(unsafe_code)]
    pub fn annotate(&mut self, index: u32, kind: u32, rgb: u32, fd: Option<OwnedFd>) -> Result<Msg, u32> {
        let page = self.page(index)?;
        let (_, height) = page.size();
        let body = read_body(fd)?;
        let mut r = Reader { bytes: &body };
        // PDF space: y grows upward from the bottom of the page.
        let pdf_rect = |x0: f64, y0: f64, x1: f64, y1: f64| ffi::PopplerRectangle {
            x1: x0.min(x1),
            y1: height - y0.max(y1),
            x2: x0.max(x1),
            y2: height - y0.min(y1),
        };
        let grow = |b: &mut ffi::PopplerRectangle, x: f64, y: f64| {
            b.x1 = b.x1.min(x);
            b.y1 = b.y1.min(y);
            b.x2 = b.x2.max(x);
            b.y2 = b.y2.max(y);
        };
        let empty = || ffi::PopplerRectangle { x1: f64::MAX, y1: f64::MAX, x2: f64::MIN, y2: f64::MIN };

        // The whole body is parsed before the first poppler call, so a malformed one allocates nothing there.
        let parsed = match kind {
            ANNOT_HIGHLIGHT => {
                let n = r.u32()? as usize;
                if n == 0 || n > MAX_RECTS {
                    return Err(ERR_BAD_REQUEST);
                }
                let mut quads = Vec::with_capacity(n);
                let mut bounds = empty();
                for _ in 0..n {
                    let rect = pdf_rect(r.f64()?, r.f64()?, r.f64()?, r.f64()?);
                    // Quad order: top left, top right, bottom left, bottom right (PDF space).
                    quads.push(ffi::PopplerQuadrilateral {
                        p1: ffi::PopplerPoint { x: rect.x1, y: rect.y2 },
                        p2: ffi::PopplerPoint { x: rect.x2, y: rect.y2 },
                        p3: ffi::PopplerPoint { x: rect.x1, y: rect.y1 },
                        p4: ffi::PopplerPoint { x: rect.x2, y: rect.y1 },
                    });
                    grow(&mut bounds, rect.x1, rect.y1);
                    grow(&mut bounds, rect.x2, rect.y2);
                }
                Parsed::Highlight(bounds, quads)
            }
            ANNOT_NOTE => {
                let (x, y) = (r.f64()?, r.f64()?);
                let text = std::str::from_utf8(r.bytes).map_err(|_| ERR_BAD_REQUEST)?;
                Parsed::Note(pdf_rect(x, y, x + 20.0, y + 20.0), CString::new(text).map_err(|_| ERR_BAD_REQUEST)?)
            }
            ANNOT_INK => {
                let strokes = r.u32()? as usize;
                if strokes == 0 || strokes > MAX_STROKES {
                    return Err(ERR_BAD_REQUEST);
                }
                let mut paths = Vec::with_capacity(strokes);
                let mut bounds = empty();
                for _ in 0..strokes {
                    let n = r.u32()? as usize;
                    if n == 0 || n > MAX_POINTS {
                        return Err(ERR_BAD_REQUEST);
                    }
                    let mut points = Vec::with_capacity(n);
                    for _ in 0..n {
                        let p = ffi::PopplerPoint { x: r.f64()?, y: height - r.f64()? };
                        grow(&mut bounds, p.x, p.y);
                        points.push(p);
                    }
                    paths.push(points);
                }
                // The stroke has width: grow the box so its edges are not cut.
                bounds.x1 -= 2.0;
                bounds.y1 -= 2.0;
                bounds.x2 += 2.0;
                bounds.y2 += 2.0;
                Parsed::Ink(bounds, paths)
            }
            ANNOT_STAMP => {
                let rect = pdf_rect(r.f64()?, r.f64()?, r.f64()?, r.f64()?);
                let (w, h) = (r.u32()?, r.u32()?);
                if w == 0 || h == 0 || w > MAX_STAMP_SIDE || h > MAX_STAMP_SIDE {
                    return Err(ERR_BAD_REQUEST);
                }
                let pixels = r.take(w as usize * h as usize * 4)?.to_vec();
                let surface = cairo::ImageSurface::create_for_data(
                    pixels,
                    cairo::Format::ARgb32,
                    i32::try_from(w).map_err(|_| ERR_BAD_REQUEST)?,
                    i32::try_from(h).map_err(|_| ERR_BAD_REQUEST)?,
                    i32::try_from(w * 4).map_err(|_| ERR_BAD_REQUEST)?,
                )
                .map_err(|_| ERR_DECODE)?;
                Parsed::Stamp(rect, surface)
            }
            _ => return Err(ERR_BAD_REQUEST),
        };

        let doc: *mut ffi::PopplerDocument = self.doc().to_glib_none().0;
        // SAFETY: each poppler_annot_*_new returns a new full reference that from_glib_full takes over. Rectangles,
        // quads and the colour are copied by poppler. A PopplerPath owns its point array (poppler_path_free
        // g_frees it), so the points go into g_malloc memory; set_ink_list copies the paths.
        let annot: poppler::Annot = unsafe {
            match parsed {
                Parsed::Highlight(mut bounds, quads) => {
                    let len = u32::try_from(quads.len()).map_err(|_| ERR_BAD_REQUEST)?;
                    let size = u32::try_from(size_of::<ffi::PopplerQuadrilateral>()).map_err(|_| ERR_DECODE)?;
                    let array = glib::ffi::g_array_sized_new(0, 0, size, len);
                    glib::ffi::g_array_append_vals(array, quads.as_ptr().cast(), len);
                    let ptr = ffi::poppler_annot_text_markup_new_highlight(doc, &raw mut bounds, array);
                    glib::ffi::g_array_unref(array);
                    if ptr.is_null() {
                        return Err(ERR_DECODE);
                    }
                    poppler::Annot::from_glib_full(ptr)
                }
                Parsed::Note(mut rect, contents) => {
                    let ptr = ffi::poppler_annot_text_new(doc, &raw mut rect);
                    if ptr.is_null() {
                        return Err(ERR_DECODE);
                    }
                    ffi::poppler_annot_set_contents(ptr, contents.as_ptr());
                    poppler::Annot::from_glib_full(ptr)
                }
                Parsed::Ink(mut bounds, strokes) => {
                    let mut paths: Vec<*mut ffi::PopplerPath> = strokes
                        .iter()
                        .map(|points| {
                            let owned: *mut ffi::PopplerPoint =
                                glib::ffi::g_malloc_n(points.len(), size_of::<ffi::PopplerPoint>()).cast();
                            std::ptr::copy_nonoverlapping(points.as_ptr(), owned, points.len());
                            ffi::poppler_path_new_from_array(owned, points.len())
                        })
                        .collect();
                    let ptr = ffi::poppler_annot_ink_new(doc, &raw mut bounds);
                    if !ptr.is_null() {
                        ffi::poppler_annot_ink_set_ink_list(ptr.cast(), paths.as_mut_ptr(), paths.len());
                        ffi::poppler_annot_set_border_width(ptr, INK_WIDTH);
                    }
                    for p in paths {
                        ffi::poppler_path_free(p);
                    }
                    if ptr.is_null() {
                        return Err(ERR_DECODE);
                    }
                    poppler::Annot::from_glib_full(ptr)
                }
                Parsed::Stamp(mut rect, surface) => {
                    let ptr = ffi::poppler_annot_stamp_new(doc, &raw mut rect);
                    if ptr.is_null() {
                        return Err(ERR_DECODE);
                    }
                    let annot = poppler::Annot::from_glib_full(ptr);
                    let mut error = std::ptr::null_mut();
                    if ffi::poppler_annot_stamp_set_custom_image(ptr.cast(), surface.to_raw_none(), &raw mut error) == 0 {
                        glib::ffi::g_clear_error(&raw mut error);
                        return Err(ERR_DECODE);
                    }
                    annot
                }
            }
        };
        if kind != ANNOT_STAMP {
            let mut c = color(rgb);
            // SAFETY: the annot is alive; poppler copies the colour.
            unsafe { ffi::poppler_annot_set_color(annot.to_glib_none().0, &raw mut c) };
        }
        // Without this flag a mark shows on the screen and is left off the paper.
        // SAFETY: the annot is alive.
        unsafe { ffi::poppler_annot_set_flags(annot.to_glib_none().0, flags_of(&annot) | ffi::POPPLER_ANNOT_FLAG_PRINT) };
        page.add_annot(&annot);
        let id = self.keep_annot(index, annot);
        Ok(Msg::new(OP_ANNOT_REPLY, index, id, 0, 0))
    }

    /// Removes an annotation that `annotate` added.
    ///
    /// # Errors
    /// `ERR_RANGE` for an unknown id.
    pub fn remove_annot(&mut self, id: u32) -> Result<Msg, u32> {
        let (index, annot) = self.take_annot(id).ok_or(ERR_RANGE)?;
        self.page(index)?.remove_annot(&annot);
        Ok(Msg::new(OP_ANNOT_REPLY, index, id, 0, 0))
    }

    /// The marks a person made on page `index`, bottom first, each with the id the other calls take. Hidden and locked
    /// ones are left out.
    ///
    /// # Errors
    /// `ERR_RANGE` for a page past the end, `ERR_DECODE` when the reply cannot be written.
    #[allow(unsafe_code)]
    pub fn marks(&mut self, index: u32) -> Result<(Msg, Option<OwnedFd>), u32> {
        const LEFT_OUT: ffi::PopplerAnnotFlag = ffi::POPPLER_ANNOT_FLAG_HIDDEN
            | ffi::POPPLER_ANNOT_FLAG_NO_VIEW
            | ffi::POPPLER_ANNOT_FLAG_READ_ONLY
            | ffi::POPPLER_ANNOT_FLAG_LOCKED;
        let page = self.page(index)?;
        let (_, height) = page.size();
        let mut kept: Vec<_> = self
            .kept_annots()
            .filter(|(_, (on, annot))| *on == index && flags_of(annot) & ffi::POPPLER_ANNOT_FLAG_HIDDEN == 0)
            .map(|(id, (_, annot))| (id, key_of(annot)))
            .collect();
        let mut out = Vec::new();
        let mut count = 0;
        for mapping in page.annot_mapping() {
            let raw: *const ffi::PopplerAnnotMapping = mapping.to_glib_none().0;
            // SAFETY: `mapping` owns a valid PopplerAnnotMapping; the annot gets a reference of its own.
            let (area, annot) = unsafe { ((*raw).area, poppler::Annot::from_glib_none((*raw).annot)) };
            let Some(kind) = kind_of(&annot) else { continue };
            if flags_of(&annot) & LEFT_OUT != 0 {
                continue;
            }
            let rgb = rgb_of(&annot);
            let key = key_of(&annot);
            let id = match kept.iter().position(|(_, k)| *k == key) {
                Some(at) => kept.swap_remove(at).0,
                None => self.keep_annot(index, annot),
            };
            // poppler reports areas with the origin at the bottom left of the page.
            push_rect(&mut out, area.x1, height - area.y2, area.x2, height - area.y1);
            for v in [id, kind, rgb] {
                out.extend_from_slice(&v.to_le_bytes());
            }
            count += 1;
            if count as usize == MAX_MARKS {
                break;
            }
        }
        let fd = if count > 0 { Some(sealed("preview-marks", &out)?) } else { None };
        Ok((Msg::new(OP_MARKS_REPLY, index, count, 0, 0), fd))
    }

    /// Shows or hides an annotation.
    ///
    /// # Errors
    /// `ERR_RANGE` for an unknown id.
    #[allow(unsafe_code)]
    pub fn show_annot(&mut self, id: u32, shown: bool) -> Result<Msg, u32> {
        let (index, annot) = self.annot(id).ok_or(ERR_RANGE)?;
        let flags = flags_of(annot);
        let flags = if shown { flags & !ffi::POPPLER_ANNOT_FLAG_HIDDEN } else { flags | ffi::POPPLER_ANNOT_FLAG_HIDDEN };
        // SAFETY: the annot is alive.
        unsafe { ffi::poppler_annot_set_flags(annot.to_glib_none().0, flags) };
        Ok(Msg::new(OP_ANNOT_REPLY, *index, id, 0, 0))
    }

    /// What an annotation says, and the name of who made it when the file has one.
    ///
    /// # Errors
    /// `ERR_RANGE` for an unknown id, `ERR_DECODE` when the reply cannot be written.
    #[allow(unsafe_code)]
    pub fn annot_text(&self, id: u32) -> Result<(Msg, Option<OwnedFd>), u32> {
        let (_, annot) = self.annot(id).ok_or(ERR_RANGE)?;
        // SAFETY: the annot is alive; poppler returns new strings, or null.
        let (text, author): (Option<glib::GString>, Option<glib::GString>) = unsafe {
            (
                Option::from_glib_full(ffi::poppler_annot_get_contents(annot.to_glib_none().0)),
                annot
                    .downcast_ref::<poppler::AnnotMarkup>()
                    .and_then(|markup| Option::from_glib_full(ffi::poppler_annot_markup_get_label(markup.to_glib_none().0))),
            )
        };
        let cut = |s: Option<glib::GString>, most: usize| {
            let mut s = s.map(String::from).unwrap_or_default();
            s.truncate(s.floor_char_boundary(most));
            s
        };
        let (text, author) = (cut(text, MAX_TEXT), cut(author, MAX_AUTHOR));
        let len = |s: &str| u32::try_from(s.len()).unwrap_or(0);
        let reply = Msg::new(OP_ANNOT_TEXT_REPLY, len(&text), len(&author), 0, 0);
        let both = text + &author;
        let fd = if both.is_empty() { None } else { Some(sealed("preview-annot-text", both.as_bytes())?) };
        Ok((reply, fd))
    }

    /// Gives an annotation another colour.
    ///
    /// # Errors
    /// `ERR_RANGE` for an unknown id.
    #[allow(unsafe_code)]
    pub fn color_annot(&mut self, id: u32, rgb: u32) -> Result<Msg, u32> {
        let (index, annot) = self.annot(id).ok_or(ERR_RANGE)?;
        let mut c = color(rgb);
        // SAFETY: the annot is alive; poppler copies the colour.
        unsafe { ffi::poppler_annot_set_color(annot.to_glib_none().0, &raw mut c) };
        Ok(Msg::new(OP_ANNOT_REPLY, *index, id, 0, 0))
    }

    /// Writes the document with its changes to `fd` (a file the window opened for writing). `forget`: hidden
    /// annotations leave the document for good first; without it they stay in the file, hidden.
    ///
    /// # Errors
    /// `ERR_BAD_REQUEST` without an fd, `ERR_DECODE` when poppler cannot write.
    pub fn save(&mut self, forget: bool, fd: Option<OwnedFd>) -> Result<Msg, u32> {
        let fd = fd.ok_or(ERR_BAD_REQUEST)?;
        if forget {
            let hidden: Vec<u32> = self
                .kept_annots()
                .filter(|(_, (_, annot))| flags_of(annot) & ffi::POPPLER_ANNOT_FLAG_HIDDEN != 0)
                .map(|(id, _)| id)
                .collect();
            for id in hidden {
                self.remove_annot(id)?;
            }
        }
        // poppler wraps the fd in a FILE* that it never flushes or closes (it leaks one per save): flush every stream,
        // or only the first buffer reaches the file.
        let saved = self.doc().save_to_fd(fd.into_raw_fd(), true);
        // SAFETY: fflush(NULL) flushes all open output streams and touches no Rust-owned memory.
        #[allow(unsafe_code)]
        unsafe {
            fflush(std::ptr::null_mut());
        }
        saved.map_err(|_| ERR_DECODE)?;
        Ok(Msg::new(OP_SAVED, 0, 0, 0, 0))
    }
}
