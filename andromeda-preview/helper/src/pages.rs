//! Whole pages: their order, turns and crop, those of another document, page numbers and a watermark. The lists of
//! pages come in sealed memfds, u32 indices.

use crate::decode::{Pdf, sealed};
use andromeda_pdf::marks::Picture;
use crate::edit::{Reader, len, read_body, read_other};
use crate::proto::{ERR_BAD_REQUEST, ERR_DECODE, ERR_RANGE, Msg, OP_EDIT_REPLY, OP_PAGES_PARTS_REPLY, OP_SAVED, OP_STAMPS_REPLY};
use andromeda_pdf::doc::Doc;
use andromeda_pdf::pages;
use andromeda_pdf::parts;
use andromeda_pdf::photo::{self, Photo};
use andromeda_pdf::sized;
use andromeda_pdf::stamp::{self, Line, Numbers, Watermark};
use rustix::fd::OwnedFd;
use std::io::Write;

/// What a page number or a watermark says is refused past these many bytes.
const MAX_WORDS: usize = 512;

type Reply = Result<(Msg, Option<OwnedFd>), u32>;

fn list(r: &Reader<'_>) -> Result<Vec<usize>, u32> {
    let (all, rest) = r.bytes.as_chunks::<4>();
    if !rest.is_empty() {
        return Err(ERR_BAD_REQUEST);
    }
    all.iter().map(|b| usize::try_from(u32::from_le_bytes(*b)).map_err(|_| ERR_RANGE)).collect()
}

fn words(r: &mut Reader<'_>) -> Result<String, u32> {
    let long = r.u32()? as usize;
    if long > MAX_WORDS {
        return Err(ERR_BAD_REQUEST);
    }
    Ok(std::str::from_utf8(r.take(long)?).map_err(|_| ERR_BAD_REQUEST)?.to_owned())
}

impl Pdf {
    /// For each page where it was when the window last heard, `u32::MAX` for a new one; empty when the pages and their
    /// sizes are as they were.
    pub(crate) fn moved(&mut self) -> Result<Vec<u32>, u32> {
        let now = self.engine()?.pages();
        if now.iter().eq(&self.known) {
            return Ok(Vec::new());
        }
        let before: std::collections::HashMap<_, _> = self.known.iter().zip(0_u32..).map(|(p, i)| (p.id, i)).collect();
        let was = now.iter().map(|p| before.get(&p.id).copied().unwrap_or(u32::MAX)).collect();
        self.known = now.to_vec();
        Ok(was)
    }

    /// Ends an edit that the engine took or not.
    fn paged(&mut self, taken: bool, id: u32) -> Reply {
        if !taken {
            return Err(ERR_RANGE);
        }
        let touched = self.engine()?.touched();
        self.edited(&touched, id)
    }

    /// # Errors
    /// `ERR_RANGE` for a page past the end or no page at all.
    pub fn arrange_pages(&mut self, fd: Option<OwnedFd>) -> Reply {
        let body = read_body(fd)?;
        let order = list(&Reader { bytes: &body })?;
        let doc = self.engine()?;
        if order.iter().copied().eq(0..doc.pages().len()) {
            return self.edited(&[], 0); // as it is: nothing to take back
        }
        let taken = pages::arrange(doc, &order);
        self.paged(taken, 0)
    }

    /// # Errors
    /// `ERR_RANGE` for a page past the end.
    pub fn turn_pages(&mut self, quarters: u32, fd: Option<OwnedFd>) -> Reply {
        let body = read_body(fd)?;
        let which = list(&Reader { bytes: &body })?;
        let taken = pages::turn(self.engine()?, &which, i64::from(quarters % 4));
        self.paged(taken, 0)
    }

    /// # Errors
    /// `ERR_RANGE` past the end.
    pub fn blank_page(&mut self, at: u32) -> Reply {
        let taken = pages::blank(self.engine()?, at as usize);
        self.paged(taken, 0)
    }

    /// # Errors
    /// `ERR_RANGE` for a page past the end or no page at all.
    pub fn pick_pages(&mut self, fd: Option<OwnedFd>) -> Result<Msg, u32> {
        let body = read_body(fd)?;
        let which = list(&Reader { bytes: &body })?;
        let count = self.engine()?.pages().len();
        if which.is_empty() || which.iter().any(|&i| i >= count) {
            return Err(ERR_RANGE);
        }
        self.picked = which;
        Ok(Msg::new(OP_SAVED, 0, 0, 0, 0))
    }

    /// # Errors
    /// `ERR_BAD_REQUEST` without an fd, `ERR_DECODE` when it cannot be written.
    pub fn pages_out(&mut self, fd: Option<OwnedFd>) -> Result<Msg, u32> {
        let mut out = std::fs::File::from(fd.ok_or(ERR_BAD_REQUEST)?);
        let picked = std::mem::take(&mut self.picked);
        let bytes = pages::own_file(self.engine()?, &picked).map_err(|_| ERR_DECODE)?;
        out.write_all(&bytes).map_err(|_| ERR_DECODE)?;
        Ok(Msg::new(OP_SAVED, 0, 0, 0, 0))
    }

    /// # Errors
    /// `ERR_DECODE` for something that is neither a document nor a picture, `ERR_RANGE` past the end.
    pub fn pages_in(&mut self, at: u32, (width, height): (u32, u32), how: u32, fd: Option<OwnedFd>) -> Reply {
        let bytes = read_other(fd)?;
        let page = if how & 1 != 0 { photo::scan } else { photo::page };
        let (taken, count) = if width > 0 && height > 0 {
            if u64::from(width) * u64::from(height) * 4 != bytes.len() as u64 {
                return Err(ERR_BAD_REQUEST);
            }
            let pixels = bytes.as_chunks::<4>().0;
            let photo = Picture { width, height, rgb: pixels.iter().flat_map(|p| [p[0], p[1], p[2]]).collect(), alpha: pixels.iter().map(|p| p[3]).collect() };
            (page(self.engine()?, at as usize, &Photo::Plain(&photo)), 1)
        } else if bytes.starts_with(&[0xff, 0xd8, 0xff]) {
            (page(self.engine()?, at as usize, &Photo::Jpeg(&bytes)), 1)
        } else {
            let from = Doc::open(bytes, b"").map_err(|_| ERR_DECODE)?;
            let all: Vec<usize> = (0..from.pages().len()).collect();
            (pages::insert(self.engine()?, &from, &all, at as usize), u32::try_from(all.len()).unwrap_or(0))
        };
        if taken && how & 2 != 0 {
            let depth = u32::try_from(self.engine()?.edits()).unwrap_or(u32::MAX);
            return Ok((Msg::new(OP_EDIT_REPLY, 0, count, depth, 0), None));
        }
        self.paged(taken, count)
    }

    /// # Errors
    /// `ERR_RANGE` for a page past the end or a part too small to see.
    pub fn crop_pages(&mut self, whole: bool, fd: Option<OwnedFd>) -> Reply {
        let body = read_body(fd)?;
        let mut r = Reader { bytes: &body };
        let area = [r.f64()?, r.f64()?, r.f64()?, r.f64()?];
        let which = list(&r)?;
        let doc = self.engine()?;
        let taken = if whole { pages::uncrop(doc, &which) } else { pages::crop(doc, &which, area) };
        self.paged(taken, 0)
    }

    /// # Errors
    /// `ERR_BAD_REQUEST` for no size, `ERR_DECODE` when the reply cannot be written.
    pub fn page_parts(&mut self, limit: u32) -> Reply {
        if limit == 0 {
            return Err(ERR_BAD_REQUEST);
        }
        let parts = parts::by_size(self.engine()?, limit as usize);
        let row = |p: &parts::Part| [p.first, p.count, p.bytes].map(|v| u32::try_from(v).unwrap_or(u32::MAX).to_le_bytes());
        let bytes: Vec<u8> = parts.iter().flat_map(row).flatten().collect();
        let count = u32::try_from(parts.len()).unwrap_or(0);
        Ok((Msg::new(OP_PAGES_PARTS_REPLY, count, 0, 0, 0), Some(crate::decode::sealed("preview-parts", &bytes)?)))
    }

    /// Pages on sheets of one size, as `OP_PAGES_SIZE` says.
    ///
    /// # Errors
    /// `ERR_RANGE` when nothing had to change or a page is not there, `ERR_BAD_REQUEST` for a malformed body.
    pub fn size_pages(&mut self, grow: bool, fd: Option<OwnedFd>) -> Reply {
        let body = read_body(fd)?;
        let mut r = Reader { bytes: &body };
        let sheet = (r.f64()?, r.f64()?);
        let which = list(&r)?;
        let taken = sized::resize(self.engine()?, &which, sheet, grow);
        self.paged(taken, 0)
    }

    /// # Errors
    /// `ERR_RANGE` for a page past the end, `ERR_BAD_REQUEST` for a malformed body.
    pub fn number_pages(&mut self, none: bool, fd: Option<OwnedFd>) -> Reply {
        let body = read_body(fd)?;
        let mut r = Reader { bytes: &body };
        let size = r.f64()?;
        let first = i64::from(r.u32()?.cast_signed());
        let zero = char::from_u32(r.u32()?).ok_or(ERR_BAD_REQUEST)?;
        let small = |v: u32| u8::try_from(v).map_err(|_| ERR_BAD_REQUEST);
        let least = small(r.u32()?)?;
        let sheets = r.u32()? == 1;
        let count = r.u32()?;
        if count > 6 {
            return Err(ERR_BAD_REQUEST);
        }
        let mut lines = Vec::new();
        for _ in 0..count {
            let place = small(r.u32()?).ok().filter(|p| *p < 6).ok_or(ERR_BAD_REQUEST)?;
            lines.push(Line { place, kind: small(r.u32()?)?, how: small(r.u32()?)?, text: words(&mut r)? });
        }
        let new = Numbers { lines, zero, size, first, least, sheets };
        let which = list(&r)?;
        let taken = stamp::number(self.engine()?, &which, (!none).then_some(&new));
        self.paged(taken, 0)
    }

    /// # Errors
    /// As for `number_pages`.
    pub fn watermark_pages(&mut self, none: bool, fd: Option<OwnedFd>) -> Reply {
        let body = read_body(fd)?;
        let mut r = Reader { bytes: &body };
        let (rgb, strong, slanted) = (r.u32()?, r.f64()?, r.u32()? == 1);
        let new = Watermark { text: words(&mut r)?, rgb, strong, slanted };
        let which = list(&r)?;
        let taken = stamp::watermark(self.engine()?, &which, (!none).then_some(&new));
        self.paged(taken, 0)
    }

    /// # Errors
    /// `ERR_DECODE` when the reply cannot be written.
    #[allow(clippy::cast_possible_truncation)]
    pub fn stamps(&mut self) -> Reply {
        let size = |n: usize| u32::try_from(n).map_err(|_| ERR_DECODE);
        let doc = self.engine()?;
        let mut out = Vec::new();
        if let Some(n) = stamp::numbers_on(doc) {
            out.extend_from_slice(&(n.size as f32).to_le_bytes());
            out.extend_from_slice(&i32::try_from(n.first).unwrap_or(1).to_le_bytes());
            for v in [u32::from(n.zero), u32::from(n.least), u32::from(n.sheets), size(n.lines.len())?] {
                out.extend_from_slice(&v.to_le_bytes());
            }
            for line in &n.lines {
                for v in [u32::from(line.place), u32::from(line.kind), u32::from(line.how), len(&line.text)] {
                    out.extend_from_slice(&v.to_le_bytes());
                }
                out.extend_from_slice(line.text.as_bytes());
            }
        }
        let numbers = out.len();
        if let Some(w) = stamp::watermark_on(doc) {
            out.extend_from_slice(&w.rgb.to_le_bytes());
            out.extend_from_slice(&(w.strong as f32).to_le_bytes());
            out.extend_from_slice(&u32::from(w.slanted).to_le_bytes());
            out.extend_from_slice(&len(&w.text).to_le_bytes());
            out.extend_from_slice(w.text.as_bytes());
        }
        let reply = Msg::new(OP_STAMPS_REPLY, size(numbers)?, size(out.len() - numbers)?, 0, 0);
        Ok((reply, if out.is_empty() { None } else { Some(sealed("preview-stamps", &out)?) }))
    }
}
