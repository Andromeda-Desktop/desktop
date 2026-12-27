//! Making a form of a page that has none, and changing one.

use crate::decode::Pdf;
use crate::edit::{Reader, listed, read_body, refused};
use crate::proto::{ERR_BAD_REQUEST, ERR_RANGE, Msg};
use andromeda_pdf::form::Kind;
use andromeda_pdf::making::{self, Edge, Making};
use rustix::fd::OwnedFd;

/// More fields than any form has.
const MOST: u32 = 20_000;
const MAX_TEXT: usize = 1 << 20;

impl Pdf {
    /// The places of page `index` that wait to be filled in though they are no fields, in the layout of
    /// `OP_FIELDS_REPLY`.
    ///
    /// # Errors
    /// `ERR_RANGE` for a page past the end, `ERR_DECODE` when the reply cannot be written.
    pub fn places(&mut self, index: u32) -> Result<(Msg, Option<OwnedFd>), u32> {
        self.page(index)?;
        let doc = self.engine()?;
        let (found, asks) = making::offered(doc, index);
        listed(&found, u32::from(asks) | u32::from(making::waits(doc)) << 1)
    }

    /// Makes fields, or changes them, as `OP_FIELDS_MAKE` says.
    ///
    /// # Errors
    /// `ERR_BAD_REQUEST` for a malformed body, `ERR_RANGE` for a field that is not there or has no place on its page,
    /// `ERR_VALUE` for a value it does not take.
    pub fn make_fields(&mut self, whole: bool, fd: Option<OwnedFd>) -> Result<(Msg, Option<OwnedFd>), u32> {
        let body = read_body(fd)?;
        let all = read(&body)?;
        let (ids, pages) = making::make(self.engine()?, &all, whole).map_err(|e| refused(&e))?;
        self.edited(&pages, ids.first().copied().unwrap_or(0))
    }

    /// Takes the fields away whose ids the body lists.
    ///
    /// # Errors
    /// `ERR_BAD_REQUEST` for a malformed body, `ERR_RANGE` when none of them is there.
    pub fn drop_fields(&mut self, fd: Option<OwnedFd>) -> Result<(Msg, Option<OwnedFd>), u32> {
        let body = read_body(fd)?;
        let ids: Vec<u32> = body.chunks_exact(4).filter_map(|c| c.try_into().ok()).map(u32::from_le_bytes).collect();
        let pages = making::remove(self.engine()?, &ids);
        if pages.is_empty() {
            return Err(ERR_RANGE);
        }
        self.edited(&pages, 0)
    }
}

fn read(body: &[u8]) -> Result<Vec<(u32, Making)>, u32> {
    let mut r = Reader { bytes: body };
    let count = r.u32()?;
    if count == 0 || count > MOST {
        return Err(ERR_BAD_REQUEST);
    }
    let mut out = Vec::new();
    let mut long = Vec::new();
    for _ in 0..count {
        let area = r.area()?;
        let (id, page, kind, flags, longest, group) = (r.u32()?, r.u32()?, r.u32()?, r.u32()?, r.u32()?, r.u32()?);
        let edge = match r.u32()? {
            0 => Edge::None,
            1 => Edge::Line,
            2 => Edge::Open,
            _ => return Err(ERR_BAD_REQUEST),
        };
        let kind = [Kind::Text, Kind::Check, Kind::Radio, Kind::Choice, Kind::List, Kind::Signature]
            .into_iter()
            .find(|k| *k as u32 == kind)
            .ok_or(ERR_BAD_REQUEST)?;
        long.push((r.u32()? as usize, r.u32()? as usize, r.u32()?));
        out.push((id, Making { page, area, kind, flags, longest: longest.min(10_000), label: String::new(), options: Vec::new(), group, edge, value: None }));
    }
    for ((_, m), (label, options, value)) in out.iter_mut().zip(long) {
        let mut text = |n: usize| {
            if n > MAX_TEXT {
                return Err(ERR_BAD_REQUEST);
            }
            std::str::from_utf8(r.take(n)?).map(str::to_owned).map_err(|_| ERR_BAD_REQUEST)
        };
        m.label = text(label)?;
        m.options = text(options)?.split('\n').map(str::trim).filter(|o| !o.is_empty()).map(str::to_owned).collect();
        // One more than its bytes, so that an empty one is not none.
        m.value = if value > 0 { Some(text(value as usize - 1)?) } else { None };
    }
    if r.bytes.is_empty() { Ok(out) } else { Err(ERR_BAD_REQUEST) }
}
