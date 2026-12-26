//! Edit: the text and pictures a page came with. The window asks what there is on a page, opens a block, and sends its
//! words after each key; the engine makes the page anew from how it was when the block was opened, so what shows is what
//! gets saved, and all of it is one step for undo.

use crate::decode::{Pdf, push_rect, sealed};
use crate::edit::{Reader, picture, read_body, write_type};
use crate::proto::{
    ERR_BAD_REQUEST, ERR_DECODE, ERR_LETTERS, ERR_RANGE, ERR_ROOM, Msg, OP_BLOCK_REPLY, OP_BLOCKS_REPLY, OP_EDIT_REPLY,
};
use andromeda_pdf::Page;
use andromeda_pdf::edit::change::{self, Done, Piece, Refused};
use andromeda_pdf::edit::layout::{self, Align, Kind, Layout};
use andromeda_pdf::edit::pictures;
use andromeda_pdf::edit::trace::Trace;
use andromeda_pdf::marks::Picture;
use rustix::fd::OwnedFd;
use std::collections::HashMap;

const MAX_PIECES: usize = 4096;
const MAX_WORDS: usize = 1 << 18;
const MAX_SIDE: u32 = 4096;
const PICTURE: u32 = 4;
/// Its lines run another way than the page.
const TILTED: u32 = 1;
/// The page is drawn on it, like a scan.
const GROUND: u32 = 2;
/// A picture hides some of it.
const UNDER: u32 = 4;
/// Nothing under the picture shows through.
const SOLID: u32 = 8;

/// What the engine read of a page, for as long as the document is as it was then.
pub(crate) struct Open {
    index: u32,
    depth: usize,
    page: Page,
    layout: Layout,
    shown: Vec<pictures::Shown>,
    /// The block the window writes in, and whether the document holds a version of it.
    block: Option<(usize, bool)>,
}

type Reply = Result<(Msg, Option<OwnedFd>), u32>;

const fn refused(e: &Refused) -> u32 {
    match e {
        Refused::Room => ERR_ROOM,
        Refused::Letters(_) => ERR_LETTERS,
        Refused::Unknown => ERR_RANGE,
        Refused::Failed(_) => ERR_DECODE,
    }
}

const fn align_number(align: Align) -> u32 {
    match align {
        Align::Left => 0,
        Align::Center => 1,
        Align::Right => 2,
        Align::Both => 3,
    }
}

fn push_u32(out: &mut Vec<u8>, v: u32) {
    out.extend_from_slice(&v.to_le_bytes());
}

fn count(n: usize) -> u32 {
    u32::try_from(n).unwrap_or(u32::MAX)
}

/// The block's box, the part of the page that looks another way now, whether its letters are not the file's own, and
/// where a caret can stand.
fn push_done(out: &mut Vec<u8>, page: &Page, done: &Done) {
    for area in [done.area, done.touched] {
        let [x0, y0, x1, y1] = page.rect_to_shown(area);
        push_rect(out, x0, y0, x1, y1);
    }
    push_u32(out, u32::from(done.stand_in));
    push_u32(out, count(done.carets.len()));
    for (at, c) in &done.carets {
        push_u32(out, count(*at));
        let (foot, head) = (page.to_shown(c[0], c[1]), page.to_shown(c[2], c[3]));
        push_rect(out, foot.0, foot.1, head.0, head.1);
    }
}

/// The colours of the page's words and boxes, those most used first.
fn colors(trace: &Trace) -> Vec<u32> {
    const MOST: usize = 12;
    let mut used: HashMap<u32, usize> = HashMap::new();
    for g in &trace.glyphs {
        *used.entry(trace.shows[g.show].ink.rgb).or_default() += 1;
    }
    for rgb in trace.shapes.iter().filter_map(|s| s.fill) {
        *used.entry(rgb).or_default() += 1;
    }
    let mut all: Vec<(u32, usize)> = used.into_iter().collect();
    all.sort_by_key(|(rgb, n)| (std::cmp::Reverse(*n), *rgb));
    all.into_iter().take(MOST).map(|c| c.0).collect()
}

impl Pdf {
    /// Reads page `index`, or takes what was read when nothing changed since.
    fn read_page(&mut self, index: u32) -> Result<(), u32> {
        let doc = self.engine()?;
        let depth = doc.edits();
        let page = *doc.pages().get(index as usize).ok_or(ERR_RANGE)?;
        if self.open.as_ref().is_some_and(|o| o.index == index && o.depth == depth && o.block.is_none_or(|b| !b.1)) {
            return Ok(());
        }
        let doc = self.engine()?;
        let layout = layout::read(doc, &page);
        let shown = pictures::pictures(&layout.trace);
        self.open = Some(Open { index, depth, page, layout, shown, block: None });
        Ok(())
    }

    /// What can be changed on page `index`: the blocks of text, then the pictures.
    ///
    /// # Errors
    /// `ERR_RANGE` for a page past the end, `ERR_DECODE`.
    pub fn blocks(&mut self, index: u32) -> Reply {
        self.read_page(index)?;
        let open = self.open.as_ref().ok_or(ERR_DECODE)?;
        let mut out = Vec::new();
        for b in &open.layout.blocks {
            let [x0, y0, x1, y1] = open.page.rect_to_shown(b.area());
            push_rect(&mut out, x0, y0, x1, y1);
            let kind = match b.kind {
                Kind::Line => 0,
                Kind::Paragraph => 1,
                Kind::Item => 2,
                Kind::Cell => 3,
            };
            push_u32(&mut out, kind);
            let under = open.shown.iter().any(|p| pictures::covers(&open.layout, p, b));
            push_u32(&mut out, if b.turn.0 > 0.999 { 0 } else { TILTED } | if under { UNDER } else { 0 });
        }
        for p in &open.shown {
            let [x0, y0, x1, y1] = open.page.rect_to_shown(p.area);
            push_rect(&mut out, x0, y0, x1, y1);
            push_u32(&mut out, PICTURE);
            push_u32(&mut out, if p.ground { GROUND } else { 0 } | if p.solid { SOLID } else { 0 });
        }
        let all = count(open.layout.blocks.len() + open.shown.len());
        let colors = colors(&open.layout.trace);
        colors.iter().for_each(|c| push_u32(&mut out, *c));
        let fd = if out.is_empty() { None } else { Some(sealed("preview-blocks", &out)?) };
        Ok((Msg::new(OP_BLOCKS_REPLY, index, all, count(open.depth), count(colors.len())), fd))
    }

    /// The words of block `block` and how they look, as `blocks` told of it when the document held `depth` edits; from
    /// then on `write_block` changes them.
    ///
    /// # Errors
    /// `ERR_RANGE` for a block that is not there, or no longer.
    pub fn open_block(&mut self, index: u32, block: u32, depth: u32) -> Reply {
        let mut open = self.taken(index, depth)?;
        let at = block as usize;
        let Some(b) = open.layout.blocks.get(at) else {
            self.open = Some(open);
            return Err(ERR_RANGE);
        };
        let pieces = change::pieces(&open.layout, b);
        let align = align_number(b.align);
        // Its own words again change nothing, and tell where the carets are.
        let doc = self.engine()?;
        let done = change::change(doc, &open.layout, at, &pieces);
        doc.rollback();
        open.block = Some((at, false));
        let page = open.page;
        self.open = Some(open);
        let done = done.map_err(|e| refused(&e))?;
        let mut out = Vec::new();
        push_done(&mut out, &page, &done);
        push_u32(&mut out, align);
        push_u32(&mut out, count(pieces.len()));
        for p in &pieces {
            write_type(&mut out, &p.look);
            push_u32(&mut out, u32::from(p.under));
            push_u32(&mut out, count(p.text.len()));
            out.extend_from_slice(p.text.as_bytes());
        }
        // The fonts by their names in the file.
        let mut fonts: Vec<u32> = pieces.iter().map(|p| p.look.font).filter(|f| *f != 0).collect();
        fonts.sort_unstable();
        fonts.dedup();
        let names: Vec<(u32, String)> = {
            let open = self.open.take().ok_or(ERR_DECODE)?;
            let doc = self.engine()?;
            let names = fonts.into_iter().filter_map(|id| Some((id, open.layout.font_name(doc, id)?))).collect();
            self.open = Some(open);
            names
        };
        push_u32(&mut out, count(names.len()));
        for (id, name) in &names {
            push_u32(&mut out, *id);
            push_u32(&mut out, count(name.len()));
            out.extend_from_slice(name.as_bytes());
        }
        Ok((Msg::new(OP_BLOCK_REPLY, index, block, 0, 0), Some(sealed("preview-block", &out)?)))
    }

    /// Gives the open block other words: the body holds the alignment (`u32::MAX`: as it is), then the pieces as
    /// `open_block` tells them. When they can't be set, the page stays as it was after the last ones.
    ///
    /// # Errors
    /// `ERR_ROOM`, `ERR_LETTERS`, `ERR_DECODE` when it would harm the page, `ERR_RANGE` when no block is open.
    pub fn write_block(&mut self, fd: Option<OwnedFd>) -> Reply {
        let body = read_body(fd)?;
        let mut r = Reader { bytes: &body };
        let align = r.u32()?;
        let n = r.u32()? as usize;
        if n > MAX_PIECES {
            return Err(ERR_BAD_REQUEST);
        }
        let mut pieces = Vec::with_capacity(n);
        for _ in 0..n {
            let look = r.look()?;
            let under = r.u32()? & 1 != 0;
            let long = r.u32()? as usize;
            if long > MAX_WORDS {
                return Err(ERR_BAD_REQUEST);
            }
            let text = std::str::from_utf8(r.take(long)?).map_err(|_| ERR_BAD_REQUEST)?.to_owned();
            pieces.push(Piece { text, look, under });
        }
        let mut open = self.open.take().ok_or(ERR_RANGE)?;
        let Some((at, made)) = open.block else { return Err(ERR_RANGE) };
        let index = open.index;
        let doc = self.engine()?;
        if doc.edits() != open.depth + usize::from(made) {
            return Err(ERR_RANGE); // something else changed the document
        }
        if made {
            doc.undo();
        }
        let was = open.layout.blocks[at].align;
        let wanted = match align {
            0 => Align::Left,
            1 => Align::Center,
            2 => Align::Right,
            3 => Align::Both,
            _ => was,
        };
        (open.layout.blocks[at].align, open.layout.blocks[at].again) = (wanted, wanted != was);
        let result = change::change(doc, &open.layout, at, &pieces);
        (open.layout.blocks[at].align, open.layout.blocks[at].again) = (was, false);
        let page = open.page;
        let done = match result {
            Ok(done) => {
                open.block = Some((at, doc.commit(vec![index])));
                done
            }
            Err(e) => {
                doc.rollback();
                if made {
                    doc.redo();
                }
                self.open = Some(open);
                return Err(refused(&e));
            }
        };
        let depth = count(doc.edits());
        self.reload()?;
        self.open = Some(open);
        self.photos.remove(&index);
        let mut out = index.to_le_bytes().to_vec();
        push_done(&mut out, &page, &done);
        Ok((Msg::new(OP_EDIT_REPLY, 1, 0, depth, 0), Some(sealed("preview-block", &out)?)))
    }

    /// Takes a block or a picture off page `index`, as `blocks` told of it when the document held `depth` edits; with
    /// `u32::MAX` the open block, with all that was changed in it.
    ///
    /// # Errors
    /// `ERR_RANGE` when it is not there or the document changed since, `ERR_DECODE`.
    pub fn remove_block(&mut self, index: u32, block: u32, depth: u32) -> Reply {
        let open = if depth == u32::MAX {
            let open = self.open.take().filter(|o| o.index == index && o.block.is_some_and(|b| count(b.0) == block)).ok_or(ERR_RANGE)?;
            if open.block.is_some_and(|b| b.1) {
                self.engine()?.undo();
            }
            open
        } else {
            self.taken(index, depth)?
        };
        let at = block as usize;
        let blocks = open.layout.blocks.len();
        let doc = self.engine()?;
        let result = if at < blocks {
            change::remove(doc, &open.layout, at).map(|_| ())
        } else {
            open.shown.get(at - blocks).ok_or(Refused::Unknown).and_then(|p| pictures::remove(doc, &open.layout.trace, p))
        };
        self.end(index, result)
    }

    /// Moves and sizes a picture to the box in `area` (4 f32).
    ///
    /// # Errors
    /// As for `remove_block`.
    pub fn place_picture(&mut self, index: u32, block: u32, depth: u32, area: &[u8]) -> Reply {
        let to = Reader { bytes: area }.area()?;
        let open = self.taken(index, depth)?;
        let at = (block as usize).checked_sub(open.layout.blocks.len()).ok_or(ERR_RANGE)?;
        let shown = open.shown.get(at).ok_or(ERR_RANGE)?;
        let doc = self.engine()?;
        let result = pictures::place(doc, &open.layout.trace, shown, open.page.rect_to_page(to));
        self.end(index, result)
    }

    /// Puts another picture in the place of one: u32 width and height, then its pixels, premultiplied BGRA.
    ///
    /// # Errors
    /// As for `remove_block`, `ERR_BAD_REQUEST` for a malformed picture.
    pub fn swap_picture(&mut self, index: u32, block: u32, depth: u32, fd: Option<OwnedFd>) -> Reply {
        let new = sent_picture(&mut Reader { bytes: &crate::edit::read_large(fd)? })?;
        let open = self.taken(index, depth)?;
        let at = (block as usize).checked_sub(open.layout.blocks.len()).ok_or(ERR_RANGE)?;
        let shown = open.shown.get(at).ok_or(ERR_RANGE)?;
        let doc = self.engine()?;
        let result = pictures::replace(doc, &open.layout.trace, shown, &new).map(|_| ());
        self.end(index, result)
    }

    /// Puts a picture on a page: the box it goes into (4 f32), then the picture as for `swap_picture`.
    ///
    /// # Errors
    /// As for `swap_picture`.
    pub fn add_picture(&mut self, index: u32, depth: u32, fd: Option<OwnedFd>) -> Reply {
        let body = crate::edit::read_large(fd)?;
        let mut r = Reader { bytes: &body };
        let into = r.area()?;
        let new = sent_picture(&mut r)?;
        let open = self.taken(index, depth)?;
        let doc = self.engine()?;
        let result = pictures::add(doc, &open.layout.trace, open.page.rect_to_page(into), &new).map(|_| ());
        self.end(index, result)
    }

    fn taken(&mut self, index: u32, depth: u32) -> Result<Open, u32> {
        self.read_page(index)?;
        self.open.take().filter(|o| count(o.depth) == depth).ok_or(ERR_RANGE)
    }

    fn end(&mut self, index: u32, result: Result<(), Refused>) -> Reply {
        let doc = self.engine()?;
        match result {
            Ok(()) => {
                doc.commit(vec![index]);
                self.edited(&[index], 0)
            }
            Err(e) => {
                doc.rollback();
                Err(refused(&e))
            }
        }
    }
}

fn sent_picture(r: &mut Reader) -> Result<Picture, u32> {
    let (w, h) = (r.u32()?, r.u32()?);
    if w == 0 || h == 0 || w > MAX_SIDE || h > MAX_SIDE {
        return Err(ERR_BAD_REQUEST);
    }
    Ok(picture(w, h, r.take(w as usize * h as usize * 4)?))
}
