//! The chapters of a document: what it has, a new list in its place, and one found from the headings on its pages.

use crate::decode::{Pdf, sealed};
use crate::edit::{Reader, read_body};
use crate::proto::{ERR_BAD_REQUEST, ERR_RANGE, Msg, OP_HEADINGS_REPLY, OP_OUTLINE_REPLY};
use andromeda_pdf::outline::{Chapter, Headings, read, write};
use rustix::fd::OwnedFd;
use std::collections::HashMap;
use std::time::{Duration, Instant};

const MOST: u32 = 20_000;
/// How long the pages are looked at before the answer goes back, so that a page can be drawn in between.
const AT_ONCE: Duration = Duration::from_millis(120);

impl Pdf {
    /// The chapters in reading order; no fd when there are none.
    ///
    /// # Errors
    /// `ERR_DECODE` when the reply cannot be written.
    pub fn outline(&mut self) -> Result<(Msg, Option<OwnedFd>), u32> {
        let chapters = self.reading(read).unwrap_or_default();
        let (count, fd) = listed(&chapters)?;
        Ok((Msg::new(OP_OUTLINE_REPLY, 0, count, 0, 0), fd))
    }

    /// Puts the list in `fd` in place of the chapters.
    ///
    /// # Errors
    /// `ERR_BAD_REQUEST` for a malformed body, `ERR_RANGE` for a chapter or a page that is not there.
    pub fn set_outline(&mut self, fd: Option<OwnedFd>) -> Result<(Msg, Option<OwnedFd>), u32> {
        let mut chapters = told(&read_body(fd)?)?;
        // An object's number is enough for the window; the rest of its name is known here.
        let known: HashMap<u32, u16> = read(self.engine()?).iter().filter_map(|c| c.own).collect();
        for id in chapters.iter_mut().filter_map(|c| c.own.as_mut()) {
            id.1 = *known.get(&id.0).ok_or(ERR_RANGE)?;
        }
        if !write(self.engine()?, &chapters) {
            return Err(ERR_RANGE);
        }
        self.edited(&[], 0)
    }

    /// Looks for headings from page `from` on, for a moment. The reply says where to go on, and holds what was found
    /// once every page was looked at.
    ///
    /// # Errors
    /// `ERR_RANGE` for a page past the end or one that is not the next, `ERR_DECODE` when the file cannot be read.
    pub fn headings(&mut self, from: u32) -> Result<(Msg, Option<OwnedFd>), u32> {
        let pages = self.count();
        let mut held = match (from, self.headings.take()) {
            (0, _) => Headings::default(),
            (from, Some((next, held))) if from == next => held,
            _ => return Err(ERR_RANGE),
        };
        let until = Instant::now() + AT_ONCE;
        let next = self.reading(|doc| {
            let mut page = from;
            while page < pages {
                held.look(doc, page as usize);
                page += 1;
                if Instant::now() > until {
                    break;
                }
            }
            page
        })?;
        if next < pages {
            self.headings = Some((next, held));
            return Ok((Msg::new(OP_HEADINGS_REPLY, next, 0, 0, 0), None));
        }
        let (count, fd) = listed(&held.chapters())?;
        Ok((Msg::new(OP_HEADINGS_REPLY, next, count, 0, 0), fd))
    }
}

/// Chapters as `OP_OUTLINE_REPLY` says.
pub(crate) fn listed(chapters: &[Chapter]) -> Result<(u32, Option<OwnedFd>), u32> {
    let (mut rows, mut titles, mut count) = (Vec::new(), Vec::new(), 0);
    for c in chapters {
        let title: String = c.title.chars().map(|c| if c.is_control() { ' ' } else { c }).collect();
        let title = title.trim();
        let Ok(long) = u32::try_from(title.len()) else { continue };
        let page = c.at.and_then(|(page, _)| u32::try_from(page).ok()).unwrap_or(u32::MAX);
        #[allow(clippy::cast_possible_truncation)]
        let down = c.at.and_then(|(_, down)| down).map_or(-1.0, |d| d as f32);
        for v in [c.own.map_or(0, |id| id.0), c.depth, page, down.to_bits(), long] {
            rows.extend_from_slice(&v.to_le_bytes());
        }
        titles.extend_from_slice(title.as_bytes());
        count += 1;
    }
    if count == 0 {
        return Ok((0, None));
    }
    rows.extend(titles);
    Ok((count, Some(sealed("preview-outline", &rows)?)))
}

fn told(body: &[u8]) -> Result<Vec<Chapter>, u32> {
    let mut r = Reader { bytes: body };
    let count = r.u32()?;
    if count > MOST {
        return Err(ERR_BAD_REQUEST);
    }
    let mut out = Vec::new();
    let mut long = Vec::new();
    for _ in 0..count {
        let (id, depth, page, down) = (r.u32()?, r.u32()?, r.u32()?, r.f64()?);
        long.push(r.u32()? as usize);
        let at = (page != u32::MAX).then_some((page as usize, (down >= 0.0).then_some(down)));
        out.push(Chapter { own: (id != 0).then_some((id, 0)), depth, title: String::new(), at });
    }
    for (c, long) in out.iter_mut().zip(long) {
        std::str::from_utf8(r.take(long)?).map_err(|_| ERR_BAD_REQUEST)?.clone_into(&mut c.title);
    }
    if r.bytes.is_empty() { Ok(out) } else { Err(ERR_BAD_REQUEST) }
}
