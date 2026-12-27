//! "Save a copy" as an Office file: the engine reads and writes it, Poppler draws the pictures that go into it.

use crate::copy::Copying;
use crate::decode::sealed;
use crate::proto::{ERR_BAD_REQUEST, ERR_DECODE, ERR_RANGE, Msg, OP_COPY_OFFICED, OP_COPY_WORDED, OP_SAVED};
use andromeda_pdf::doc::Doc;
use andromeda_pdf::office::page::{Area, Why};
use andromeda_pdf::placed;
use andromeda_pdf::office::{self, Painted, Painter, docx, xlsx};
use rustix::fd::OwnedFd;
use std::fs::File;
use std::io::{Seek, SeekFrom, Write};

pub const WORD: u32 = 1;
pub const EXCEL: u32 = 2;
/// The larger side of a picture in the file, in pixels.
const LARGEST: f64 = 8192.0;
/// Of the work, the part that reads.
const READING: f64 = 0.75;
/// Pages of a long document that tell whether it has words.
const ENOUGH: usize = 60;

fn why(w: Why) -> u32 {
    match w {
        Why::Scan => 1,
        Why::Letters => 2,
        Why::Columns => 3,
        Why::Figures => 4,
        Why::Lost => 5,
    }
}

struct Pages(Option<poppler::Document>);

impl Painter for Pages {
    fn open(&mut self, bytes: Vec<u8>) -> bool {
        self.0 = poppler::Document::from_bytes(&glib::Bytes::from_owned(bytes), None).ok();
        self.0.is_some()
    }

    fn paint(&mut self, page: usize, area: Area, scale: f64) -> Option<Painted> {
        let page = self.0.as_ref()?.page(i32::try_from(page).ok()?)?;
        #[allow(clippy::cast_possible_truncation)]
        let pixels = |from: f64, to: f64| ((to - from) * scale).round().clamp(1.0, LARGEST) as i32;
        let (w, h) = (pixels(area[0], area[2]), pixels(area[1], area[3]));
        let mut surface = cairo::ImageSurface::create(cairo::Format::Rgb24, w, h).ok()?;
        {
            let cr = cairo::Context::new(&surface).ok()?;
            cr.set_source_rgb(1.0, 1.0, 1.0);
            cr.paint().ok()?;
            cr.scale(scale, scale);
            cr.translate(-area[0], -area[1]);
            page.render(&cr);
        }
        surface.flush();
        let (width, height, stride) = (usize::try_from(w).ok()?, usize::try_from(h).ok()?, usize::try_from(surface.stride()).ok()?);
        let data = surface.data().ok()?;
        let pixels = data.chunks_exact(stride).flat_map(|row| &row[..width * 4]).copied().collect();
        Some(Painted { width, height, pixels })
    }
}

impl Copying {
    fn which(&self, first: u32, count: u32) -> Vec<usize> {
        let all = usize::try_from(self.now.n_pages()).unwrap_or(0);
        (first as usize..(first as usize).saturating_add(count as usize).min(all)).collect()
    }

    /// Takes the four bytes that say how far a file is.
    ///
    /// # Errors
    /// `ERR_BAD_REQUEST` without them.
    pub fn tell(&mut self, fd: Option<OwnedFd>) -> Result<Msg, u32> {
        self.far = Some(File::from(fd.ok_or(ERR_BAD_REQUEST)?));
        Ok(Msg::new(OP_SAVED, 0, 0, 0, 0))
    }

    /// Writes pages as an Office file and says which places may not be as they were.
    ///
    /// # Errors
    /// `ERR_BAD_REQUEST` for another kind of file, `ERR_RANGE` without a page, `ERR_DECODE` when it cannot be made.
    pub fn office(&mut self, kind: u32, first: u32, count: u32, fd: Option<OwnedFd>) -> Result<(Msg, Option<OwnedFd>), u32> {
        let mut out = File::from(fd.ok_or(ERR_BAD_REQUEST)?);
        if kind != WORD && kind != EXCEL {
            return Err(ERR_BAD_REQUEST);
        }
        let which = self.which(first, count);
        if which.is_empty() {
            return Err(ERR_RANGE);
        }
        let doc = Doc::open(self.bytes.clone(), b"").map_err(|_| ERR_DECODE)?;
        let far = &mut self.far;
        let mut going = |part: f64| {
            #[allow(clippy::cast_possible_truncation, clippy::cast_sign_loss)]
            let now = (part.clamp(0.0, 1.0) * 1000.0) as u32;
            if let Some(file) = far.as_mut() {
                let _ = file.seek(SeekFrom::Start(0)).and_then(|_| file.write_all(&now.to_le_bytes()));
            }
            true
        };
        let read = office::read(&doc, &which, &mut |p| going(p * READING)).map_err(|_| ERR_DECODE)?.ok_or(ERR_DECODE)?;
        let (made, places, sheets) = if kind == EXCEL {
            match xlsx::write(&read) {
                Some(made) => (made.bytes, made.places, made.sheets),
                // Nothing to make a sheet of.
                None => return Ok((Msg::new(OP_COPY_OFFICED, 0, 0, 0, 0), None)),
            }
        } else {
            let made = docx::write(&doc, &read, &mut Pages(None), &mut |p| going(READING + p * (1.0 - READING))).map_err(|_| ERR_DECODE)?.ok_or(ERR_DECODE)?;
            (made, read.places(), 0)
        };
        out.write_all(&made).map_err(|_| ERR_DECODE)?;
        let mut told = Vec::with_capacity(places.len() * 28);
        let number = |n: usize| u32::try_from(n).unwrap_or(u32::MAX);
        for p in &places {
            for n in [why(p.why), number(p.page), number(p.last)] {
                told.extend(n.to_le_bytes());
            }
            #[allow(clippy::cast_possible_truncation)]
            told.extend(p.area.iter().flat_map(|v| (*v as f32).to_le_bytes()));
        }
        let fd = if places.is_empty() { None } else { Some(sealed("preview-places", &told)?) };
        Ok((Msg::new(OP_COPY_OFFICED, number(places.len()), number(which.len()), number(sheets), 0), fd))
    }

    /// The pages that a picture covers most of.
    fn covered(&self) -> Vec<usize> {
        let Ok(doc) = Doc::open(self.bytes.clone(), b"") else { return Vec::new() };
        let pages = doc.pages();
        let most = |p: &placed::Place| {
            pages.get(p.page as usize).is_some_and(|page| {
                let ((w, h), a) = (page.size(), page.rect_to_shown(p.area));
                (a[2].min(w) - a[0].max(0.0)) * (a[3].min(h) - a[1].max(0.0)) > 0.5 * w * h
            })
        };
        placed::places(&doc).values().filter(|p| most(p)).map(|p| p.page as usize).collect()
    }

    /// Whether pages have words, or are only pictures of them.
    #[must_use]
    pub fn words(&self, first: u32, count: u32) -> Msg {
        let which = self.which(first, count);
        let step = which.len().div_ceil(ENOUGH).max(1);
        let (mut looked, mut pictures) = (0, 0);
        let covered = self.covered();
        for &i in which.iter().step_by(step) {
            let Some(page) = i32::try_from(i).ok().and_then(|i| self.now.page(i)) else { continue };
            looked += 1;
            let words = page.text().is_some_and(|t| t.chars().filter(|c| !c.is_whitespace()).nth(7).is_some());
            pictures += u32::from(!words && covered.contains(&i));
        }
        Msg::new(OP_COPY_WORDED, looked, pictures, 0, 0)
    }
}
