//! The links of a page: what they cover and where they go, and new places for them.

use crate::decode::{Pdf, push_rect, sealed};
use crate::edit::{Reader, read_body};
use crate::proto::{ERR_BAD_REQUEST, ERR_RANGE, LINK_PAGE, LINK_URI, Msg, OP_LINKS_REPLY};
use andromeda_pdf::links::{self, Goes};
use rustix::fd::OwnedFd;

const MOST: usize = 4096;

impl Pdf {
    /// The links of page `index`; no fd when there are none.
    ///
    /// # Errors
    /// `ERR_RANGE` for a page past the end, `ERR_DECODE` when the reply cannot be written.
    pub fn links(&self, index: u32) -> Result<(Msg, Option<OwnedFd>), u32> {
        self.page(index)?;
        let all = self.reading(|doc| links::list(doc, index as usize)).unwrap_or_default();
        let (mut rows, mut addresses, mut count) = (Vec::new(), Vec::new(), 0);
        for link in all.iter().take(MOST) {
            let (kind, value, down) = match &link.goes {
                Goes::Page(page, down) => (LINK_PAGE, u32::try_from(*page).unwrap_or(0), *down),
                Goes::Address(address) => (LINK_URI, u32::try_from(address.len()).unwrap_or(0), None),
            };
            let [x0, y0, x1, y1] = link.area;
            push_rect(&mut rows, x0, y0, x1, y1);
            #[allow(clippy::cast_possible_truncation)]
            let down = down.map_or(-1.0, |d| d as f32);
            for v in [kind, value, link.id, down.to_bits()] {
                rows.extend_from_slice(&v.to_le_bytes());
            }
            if let Goes::Address(address) = &link.goes {
                addresses.extend_from_slice(address.as_bytes());
            }
            count += 1;
        }
        rows.extend(addresses);
        let fd = if count > 0 { Some(sealed("preview-links", &rows)?) } else { None };
        Ok((Msg::new(OP_LINKS_REPLY, index, count, 0, 0), fd))
    }

    /// Makes a link on page `index`, or points link `id` somewhere else, as `OP_LINK_SET` says.
    ///
    /// # Errors
    /// `ERR_BAD_REQUEST` for a malformed body, `ERR_RANGE` for a link or a page that is not there.
    pub fn set_link(&mut self, index: u32, id: u32, kind: u32, page: u32, fd: Option<OwnedFd>) -> Result<(Msg, Option<OwnedFd>), u32> {
        let body = read_body(fd)?;
        let mut r = Reader { bytes: &body };
        let down = r.f64()?;
        let count = r.u32()? as usize;
        if count > MOST {
            return Err(ERR_BAD_REQUEST);
        }
        let areas = (0..count).map(|_| r.area()).collect::<Result<Vec<_>, _>>()?;
        let goes = match kind {
            LINK_PAGE => Goes::Page(page as usize, (down >= 0.0).then_some(down)),
            LINK_URI => Goes::Address(std::str::from_utf8(r.bytes).map_err(|_| ERR_BAD_REQUEST)?.to_owned()),
            _ => return Err(ERR_BAD_REQUEST),
        };
        let engine = self.engine()?;
        let made = if id == 0 { links::add(engine, index, &areas, &goes).map(|id| (index, id)) } else { links::change(engine, id, &goes).map(|page| (page, id)) };
        let (index, id) = made.ok_or(ERR_RANGE)?;
        self.edited(&[index], id)
    }

    /// Takes link `id` away.
    ///
    /// # Errors
    /// `ERR_RANGE` when there is none.
    pub fn drop_link(&mut self, id: u32) -> Result<(Msg, Option<OwnedFd>), u32> {
        let index = links::remove(self.engine()?, id).ok_or(ERR_RANGE)?;
        self.edited(&[index], 0)
    }
}
