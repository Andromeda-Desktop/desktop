//! "Save a copy": makes the smaller, locked or cleaned file and shows what that does to its pictures, in a process of
//! its own, so the open document keeps drawing meanwhile. The window sends the document with all its changes, open.

use crate::decode::{paint, sealed};
use crate::edit::read_all;
use crate::proto::{
    ERR_BAD_REQUEST, ERR_DECODE, ERR_RANGE, ERR_TOO_LARGE, Msg, OP_COPY_INFO, OP_COPY_INSIDE_REPLY, OP_COPY_MADE, OP_PAGE, OP_SAVED,
};
use crate::turn::Turn;
use andromeda_pdf::copy::{self, Shrink};
use andromeda_pdf::doc::Doc;
use andromeda_pdf::pictures::{Picture, pictures, sheets};
use andromeda_pdf::placed::Place;
use andromeda_pdf::qpdf::{Protect, Write as How};
use rustix::fd::OwnedFd;
use std::io::Write;

/// Past this the document does not fit twice in the sandbox's memory.
const MOST: u64 = 512 << 20;
/// The slider's place for "pictures stay as they are".
pub const KEEP: u8 = 255;
pub const CLEAN: u8 = 1;
/// Pixels per point of the pictures that compare: twice the size on a plain screen.
const CLOSE: f64 = 2.0;

pub struct Copying {
    pub(crate) bytes: Vec<u8>,
    pub(crate) now: poppler::Document,
    then: Option<poppler::Document>,
    /// The picture the two crops show, in points from the top left of its page.
    look: Option<(u32, [f64; 4])>,
    pub(crate) made: Vec<u8>,
    /// Where the window reads how far an Office file is.
    pub(crate) far: Option<std::fs::File>,
    inside: Option<Inside>,
}

/// The pictures inside some of the pages.
struct Inside {
    doc: Doc,
    pictures: Vec<Picture>,
    /// Each of them on a page of its own, once one has to be drawn.
    sheets: Option<poppler::Document>,
}

fn halves(v: usize) -> (u32, u32) {
    let v = v as u64;
    #[allow(clippy::cast_possible_truncation)]
    (v as u32, (v >> 32) as u32)
}

pub(crate) fn drawn(bytes: &[u8], password: Option<&str>) -> Result<poppler::Document, u32> {
    poppler::Document::from_bytes(&glib::Bytes::from(bytes), password).map_err(|_| ERR_DECODE)
}

impl Copying {
    /// Takes the document in and says what is in it.
    ///
    /// # Errors
    /// `ERR_BAD_REQUEST` without a file, `ERR_DECODE` for one that cannot be read.
    pub fn open(fd: Option<OwnedFd>) -> Result<(Self, Msg, Option<OwnedFd>), u32> {
        let bytes = read_all(&std::fs::File::from(fd.ok_or(ERR_BAD_REQUEST)?), MOST)?;
        let doc = Doc::open(bytes.clone(), b"").map_err(|_| ERR_DECODE)?;
        let look = copy::largest(&doc).map(|Place { page, area, .. }| (page, doc.pages()[page as usize].rect_to_shown(area)));
        let told = copy::details(&doc);
        let has = |on: bool, bit: u32| if on { bit } else { 0 };
        let bits = has(told.author.is_some(), 1)
            | has(told.about, 2)
            | has(told.older_versions > 0, 4)
            | has(told.photos > 0, 8)
            | has(told.attached > 0, 16)
            | has(told.scripts, 32);
        let author = told.author.unwrap_or_default();
        let fd = if author.is_empty() { None } else { Some(sealed("preview-author", author.as_bytes())?) };
        let now = drawn(&bytes, None)?;
        let pages = u32::try_from(now.n_pages()).unwrap_or(0);
        let (low, high) = halves(bytes.len());
        let info = Msg { op: OP_COPY_INFO, a: low, b: high, c: pages, d: u32::from(look.is_some()), e: bits };
        Ok((Self { bytes, now, then: None, look, made: Vec::new(), far: None, inside: None }, info, fd))
    }

    /// Makes the copy: the payload is the slider's place, the flags and the new password in UTF-8.
    ///
    /// # Errors
    /// `ERR_BAD_REQUEST` for a malformed payload, `ERR_DECODE` when the copy cannot be made.
    pub fn make(&mut self, payload: &[u8]) -> Result<Msg, u32> {
        let [sharp, flags, password @ ..] = payload else { return Err(ERR_BAD_REQUEST) };
        let password = std::str::from_utf8(password).map_err(|_| ERR_BAD_REQUEST)?;
        self.made = self.copy(*sharp, *flags & CLEAN != 0, password)?;
        let then = drawn(&self.made, (!password.is_empty()).then_some(password))?;
        if then.n_pages() != self.now.n_pages() {
            self.made = Vec::new();
            return Err(ERR_DECODE);
        }
        self.then = Some(then);
        let (low, high) = halves(self.made.len());
        Ok(Msg::new(OP_COPY_MADE, low, high, 0, 0))
    }

    fn copy(&self, sharp: u8, clean: bool, password: &str) -> Result<Vec<u8>, u32> {
        let protect = if password.is_empty() { Protect::Open } else { Protect::Password(password) };
        if sharp == KEEP && !clean && password.is_empty() {
            return Ok(self.bytes.clone());
        }
        let mut doc = Doc::open(self.bytes.clone(), b"").map_err(|_| ERR_DECODE)?;
        if sharp != KEEP {
            copy::shrink(&mut doc, Shrink::at(sharp));
        }
        if clean {
            copy::clean(&mut doc);
        }
        let made = doc.save(&How { pack: true, protect }).map_err(|_| ERR_DECODE)?;
        // A file that was packed well already can only grow.
        if !clean && password.is_empty() && made.len() >= self.bytes.len() { Ok(self.bytes.clone()) } else { Ok(made) }
    }

    /// A part of the largest picture, `w` x `h` pixels, as it is now or as the copy has it.
    ///
    /// # Errors
    /// `ERR_RANGE` without a picture or a copy.
    pub fn crop(&self, then: bool, w: u32, h: u32, scale: u32) -> Result<(Msg, OwnedFd), u32> {
        if w == 0 || h == 0 || w > 2048 || h > 2048 {
            return Err(ERR_TOO_LARGE);
        }
        let (index, area) = self.look.ok_or(ERR_RANGE)?;
        let doc = if then { self.then.as_ref().ok_or(ERR_RANGE)? } else { &self.now };
        let page = doc.page(i32::try_from(index).map_err(|_| ERR_RANGE)?).ok_or(ERR_RANGE)?;
        // Close enough to see the grain; never past the picture's own edges when it is large enough.
        let sides = ((area[2] - area[0]).max(1.0), (area[3] - area[1]).max(1.0));
        let scale = (CLOSE * f64::from(scale.clamp(100, 400)) / 100.0).max(f64::from(w) / sides.0).max(f64::from(h) / sides.1);
        #[allow(clippy::cast_possible_truncation, clippy::cast_sign_loss)]
        let from = |a: f64, b: f64, len: u32| (f64::midpoint(a, b) * scale - f64::from(len) / 2.0).max(0.0) as u32;
        let (x, y) = (from(area[0], area[2], w), from(area[1], area[3], h));
        let mut surface = paint(&page, Turn::default(), scale, x, y, w, h)?;
        let stride = u32::try_from(surface.stride()).map_err(|_| ERR_DECODE)?;
        let data = surface.data().map_err(|_| ERR_DECODE)?;
        Ok((Msg::new(OP_PAGE, index, w, h, stride), sealed("preview-crop", &data)?))
    }

    /// Writes the copy.
    ///
    /// # Errors
    /// `ERR_RANGE` before one is made, `ERR_DECODE` when it cannot be written.
    pub fn save(&self, fd: Option<OwnedFd>) -> Result<Msg, u32> {
        if self.made.is_empty() {
            return Err(ERR_RANGE);
        }
        std::fs::File::from(fd.ok_or(ERR_BAD_REQUEST)?).write_all(&self.made).map_err(|_| ERR_DECODE)?;
        Ok(Msg::new(OP_SAVED, 0, 0, 0, 0))
    }

    /// Writes page `index` as a picture `width` pixels wide: PNG, or JPEG with `photo`.
    ///
    /// # Errors
    /// `ERR_RANGE` for a page past the end, `ERR_TOO_LARGE`, `ERR_DECODE` when it cannot be written.
    pub fn picture(&self, index: u32, width: u32, photo: bool, fd: Option<OwnedFd>) -> Result<Msg, u32> {
        let mut out = std::io::BufWriter::new(std::fs::File::from(fd.ok_or(ERR_BAD_REQUEST)?));
        let page = i32::try_from(index).ok().filter(|&i| i < self.now.n_pages()).and_then(|i| self.now.page(i)).ok_or(ERR_RANGE)?;
        let (w, h) = page.size();
        if width == 0 || width > crate::decode::MAX_WIDTH || w <= 0.0 {
            return Err(ERR_TOO_LARGE);
        }
        let scale = f64::from(width) / w;
        #[allow(clippy::cast_possible_truncation, clippy::cast_sign_loss)]
        let height = ((h * scale).round() as u32).clamp(1, crate::decode::MAX_HEIGHT);
        let mut surface = paint(&page, Turn::default(), scale, 0, 0, width, height)?;
        if photo {
            let bytes = as_photo(&mut surface, 90)?;
            out.write_all(&bytes).map_err(|_| ERR_DECODE)?;
        } else {
            surface.write_to_png(&mut out).map_err(|_| ERR_DECODE)?;
        }
        out.flush().map_err(|_| ERR_DECODE)?;
        Ok(Msg::new(OP_SAVED, 0, 0, 0, 0))
    }

    /// Finds the pictures inside `count` pages from `first`.
    ///
    /// # Errors
    /// `ERR_DECODE` for a document that cannot be read.
    pub fn inside(&mut self, first: u32, count: u32) -> Result<(Msg, Option<OwnedFd>), u32> {
        let doc = Doc::open(self.bytes.clone(), b"").map_err(|_| ERR_DECODE)?;
        let most = doc.pages().len();
        let from = (first as usize).min(most);
        let pictures = pictures(&doc, from..from.saturating_add(count as usize).min(most));
        let rows: Vec<u8> = pictures.iter().flat_map(|p| [p.page, u32::from(p.photo)]).flat_map(u32::to_le_bytes).collect();
        let fd = if rows.is_empty() { None } else { Some(sealed("preview-inside", &rows)?) };
        let found = u32::try_from(pictures.len()).map_err(|_| ERR_TOO_LARGE)?;
        self.inside = Some(Inside { doc, pictures, sheets: None });
        Ok((Msg::new(OP_COPY_INSIDE_REPLY, found, 0, 0, 0), fd))
    }

    /// Writes picture `index` of those: a JPEG as it is in the document, any other with one pixel for each it has.
    ///
    /// # Errors
    /// `ERR_RANGE` for one that was not found, `ERR_DECODE` when it cannot be drawn or written.
    pub fn lift(&mut self, index: u32, fd: Option<OwnedFd>) -> Result<Msg, u32> {
        let mut out = std::io::BufWriter::new(std::fs::File::from(fd.ok_or(ERR_BAD_REQUEST)?));
        let inside = self.inside.as_mut().ok_or(ERR_RANGE)?;
        let picture = inside.pictures.get(index as usize).ok_or(ERR_RANGE)?;
        if let Some(bytes) = picture.jpeg(&inside.doc) {
            out.write_all(&bytes).map_err(|_| ERR_DECODE)?;
        } else {
            if inside.sheets.is_none() {
                let doc = Doc::open(self.bytes.clone(), b"").map_err(|_| ERR_DECODE)?;
                inside.sheets = Some(drawn(&sheets(doc, &inside.pictures).ok_or(ERR_DECODE)?, None)?);
            }
            let sheet = inside.sheets.as_ref().and_then(|s| s.page(i32::try_from(index).ok()?)).ok_or(ERR_DECODE)?;
            let mut surface = alone(&sheet)?;
            if picture.photo {
                out.write_all(&as_photo(&mut surface, 95)?).map_err(|_| ERR_DECODE)?;
            } else {
                surface.write_to_png(&mut out).map_err(|_| ERR_DECODE)?;
            }
        }
        out.flush().map_err(|_| ERR_DECODE)?;
        Ok(Msg::new(OP_SAVED, 0, 0, 0, 0))
    }
}

/// A page with one pixel to the point and nothing under it, without a cover when nothing shows through.
fn alone(page: &poppler::Page) -> Result<cairo::ImageSurface, u32> {
    let side = |v: f64| {
        #[allow(clippy::cast_possible_truncation)]
        let v = v.round() as i32;
        v.clamp(1, 32_000)
    };
    let (w, h) = (side(page.size().0), side(page.size().1));
    let mut surface = cairo::ImageSurface::create(cairo::Format::ARgb32, w, h).map_err(|_| ERR_DECODE)?;
    page.render(&cairo::Context::new(&surface).map_err(|_| ERR_DECODE)?);
    surface.flush();
    let whole = surface.data().map_err(|_| ERR_DECODE)?.as_chunks::<4>().0.iter().all(|p| p[3] == 255);
    if !whole {
        return Ok(surface);
    }
    let stride = surface.stride();
    let data = surface.take_data().map_err(|_| ERR_DECODE)?;
    cairo::ImageSurface::create_for_data(data, cairo::Format::Rgb24, w, h, stride).map_err(|_| ERR_DECODE)
}

/// What is drawn as a JPEG.
fn as_photo(surface: &mut cairo::ImageSurface, quality: u8) -> Result<Vec<u8>, u32> {
    let side = |v: i32| usize::try_from(v).map_err(|_| ERR_DECODE);
    let (w, h, stride) = (side(surface.width())?, side(surface.height())?, side(surface.stride())?);
    let data = surface.data().map_err(|_| ERR_DECODE)?;
    let mut rgb = Vec::with_capacity(w * h * 3);
    for row in data.chunks_exact(stride) {
        for p in row[..w * 4].as_chunks::<4>().0 {
            rgb.extend([p[2], p[1], p[0]]);
        }
    }
    copy::jpeg(w, h, rgb, quality).ok_or(ERR_DECODE)
}
