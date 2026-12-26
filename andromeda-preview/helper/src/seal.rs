//! Seals: what a document says about who made one, and the file with a place for a new one. Keys never come here: the
//! window signs the bytes and puts the signature into that place.

use crate::decode::{Pdf, sealed};
use crate::edit::{Reader, len, picture, read_all, read_body};
use crate::proto::{ERR_BAD_REQUEST, ERR_DECODE, ERR_RANGE, ERR_READ_ONLY, Msg, OP_SAVED, OP_SEAL_OPEN, OP_SEALS_REPLY};
use andromeda_pdf::marks::Picture;
use andromeda_pdf::seal::{self, Change, New};
use rustix::fd::OwnedFd;
use std::io::Write;

type Reply = Result<(Msg, Option<OwnedFd>), u32>;

/// The certificates a computer trusts take a quarter of this.
const MOST_ROOTS: u64 = 4 << 20;
const MOST_WORDS: usize = 512;
const NONE: u32 = u32::MAX;

/// What a new seal shows and says, until the file is made.
#[derive(Default)]
pub struct Look {
    field: Option<u32>,
    place: Option<(u32, [f64; 4])>,
    picture: Option<Picture>,
    alone: bool,
    texts: [String; 3],
}

fn put(out: &mut Vec<u8>, v: u32) {
    out.extend_from_slice(&v.to_le_bytes());
}

fn change(out: &mut Vec<u8>, change: &Change) {
    let (kind, page, text) = match change {
        Change::Page(page) => (1, *page, ""),
        Change::Pages => (2, NONE, ""),
        Change::Removed(page) => (3, *page, ""),
        Change::Other => (4, NONE, ""),
        Change::Filled(name) => (5, NONE, name.as_str()),
        Change::Marked(page) => (6, *page, ""),
        Change::Sealed(page) => (7, *page, ""),
    };
    for v in [kind, page, len(text)] {
        put(out, v);
    }
    out.extend_from_slice(text.as_bytes());
}

impl Pdf {
    /// The seals of the document. `fd`: the certificates, PEM, of those who vouch for others.
    ///
    /// # Errors
    /// `ERR_DECODE` when the reply cannot be written.
    #[allow(clippy::cast_possible_truncation)]
    pub fn seals(&mut self, fd: Option<OwnedFd>) -> Reply {
        if !self.has_form() {
            return Ok((Msg::new(OP_SEALS_REPLY, 0, 0, 0, 0), None)); // a seal is a field
        }
        let roots = fd.map(std::fs::File::from).and_then(|f| read_all(&f, MOST_ROOTS).ok()).unwrap_or_default();
        self.seals = seal::read(self.engine()?, &roots);
        let mut out = Vec::new();
        for s in &self.seals {
            let g = &s.signer;
            let flags = u32::from(g.valid) | u32::from(g.stamped) << 1 | u32::from(s.altered) << 2 | u32::from(s.time_only) << 3;
            for v in [g.state as u32, g.trust as u32, flags, s.page.unwrap_or(NONE)] {
                put(&mut out, v);
            }
            for v in s.area {
                out.extend_from_slice(&(v as f32).to_le_bytes());
            }
            out.extend_from_slice(&g.made.to_le_bytes());
            out.extend_from_slice(&g.until.to_le_bytes());
            out.extend_from_slice(&g.print);
            put(&mut out, u32::try_from(s.changes.len()).unwrap_or(0));
            for text in [&g.name, &g.company, &g.issuer, &s.reason] {
                let text = &text[..text.floor_char_boundary(MOST_WORDS)];
                put(&mut out, len(text));
                out.extend_from_slice(text.as_bytes());
            }
            for c in &s.changes {
                change(&mut out, c);
            }
        }
        let count = u32::try_from(self.seals.len()).unwrap_or(0);
        Ok((Msg::new(OP_SEALS_REPLY, 0, count, 0, 0), if out.is_empty() { None } else { Some(sealed("preview-seals", &out)?) }))
    }

    /// Takes in what the next seal shows.
    ///
    /// # Errors
    /// `ERR_BAD_REQUEST` for a malformed body.
    pub fn seal_look(&mut self, fd: Option<OwnedFd>) -> Result<Msg, u32> {
        let body = read_body(fd)?;
        let mut r = Reader { bytes: &body };
        let (field, page) = (r.u32()?, r.u32()?);
        let area = r.area()?;
        let (width, height, alone) = (r.u32()?, r.u32()?, r.u32()? == 1);
        let mut look = Look { field: (field != 0).then_some(field), place: (page != NONE).then_some((page, area)), alone, ..Look::default() };
        for text in &mut look.texts {
            let long = r.u32()? as usize;
            if long > MOST_WORDS {
                return Err(ERR_BAD_REQUEST);
            }
            std::str::from_utf8(r.take(long)?).map_err(|_| ERR_BAD_REQUEST)?.clone_into(text);
        }
        if u64::from(width) * u64::from(height) * 4 != r.bytes.len() as u64 {
            return Err(ERR_BAD_REQUEST);
        }
        look.picture = (width > 0 && height > 0).then(|| picture(width, height, r.bytes));
        self.look = Some(look);
        Ok(Msg::new(OP_SAVED, 0, 0, 0, 0))
    }

    /// Writes the document with a place for that seal's signature.
    ///
    /// # Errors
    /// `ERR_RANGE` before a look came, `ERR_READ_ONLY` for a document that takes no more seals, `ERR_DECODE` when it
    /// cannot be written.
    #[allow(clippy::cast_possible_truncation)]
    pub fn seal_open(&mut self, fd: Option<OwnedFd>) -> Result<Msg, u32> {
        let mut out = std::fs::File::from(fd.ok_or(ERR_BAD_REQUEST)?);
        let look = self.look.take().ok_or(ERR_RANGE)?;
        let [name, line, reason] = &look.texts;
        let new = New { field: look.field, place: look.place, picture: look.picture.as_ref(), alone: look.alone, name, line, reason };
        let made = self.engine()?.sealed(&new).map_err(|e| {
            eprintln!("andromeda-preview-helper: seal: {e}");
            ERR_READ_ONLY
        })?;
        out.write_all(&made.bytes).map_err(|_| ERR_DECODE)?;
        let at = made.at as u64;
        Ok(Msg::new(OP_SEAL_OPEN, at as u32, (at >> 32) as u32, u32::try_from(made.room).map_err(|_| ERR_DECODE)?, 0))
    }

    /// Writes the document as it was when seal `index` of the last list was made.
    ///
    /// # Errors
    /// `ERR_RANGE` for one it has not, `ERR_DECODE` when it cannot be written.
    pub fn as_sealed(&mut self, index: u32, fd: Option<OwnedFd>) -> Result<Msg, u32> {
        let mut out = std::fs::File::from(fd.ok_or(ERR_BAD_REQUEST)?);
        let end = self.seals.get(index as usize).map(|s| s.end).filter(|&e| e > 0).ok_or(ERR_RANGE)?;
        let bytes = self.engine()?.as_sealed(end).ok_or(ERR_RANGE)?;
        out.write_all(&bytes).map_err(|_| ERR_DECODE)?;
        Ok(Msg::new(OP_SAVED, 0, 0, 0, 0))
    }
}
