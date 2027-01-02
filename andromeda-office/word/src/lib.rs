//! Word files for Andromeda: opened, laid out page by page as Word does, drawn, read and searched.
//! The parts under `../engine` do the work; this is what the Viewer's helper asks.

pub mod edit;
pub mod pen;
pub mod source;
pub mod text;
pub mod xml;

use std::collections::HashMap;
use wordcraft_doc::{Block, Document, Pos, StoryRef};
use wordcraft_fonts::FontDb;
use wordcraft_layout::display::{DisplayOptions, Draw, page_display};
use wordcraft_layout::{DocLayout, LayoutCache, LayoutOptions, layout};
use wordcraft_render::{Affine, RenderOptions, render_region};

/// A box in points from the top left of its page: x0, y0, x1, y1.
pub type Area = [f64; 4];

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Error {
    /// It is locked, and no password or a wrong one came with it.
    Password,
    /// Not a Word file at all.
    NotWord,
    Damaged,
}

/// Where a link goes.
#[derive(Clone, Debug, PartialEq)]
pub enum Goes {
    Page(usize, Option<f64>),
    Address(String),
}

#[derive(Clone, Debug, PartialEq)]
pub struct Link {
    pub area: Area,
    pub goes: Goes,
}

/// A heading of the document, for its outline.
#[derive(Clone, Debug, PartialEq)]
pub struct Chapter {
    pub title: String,
    /// 0 for the top.
    pub depth: u32,
    pub page: Option<(usize, f64)>,
}

pub struct Word {
    doc: Document,
    pages: DocLayout,
    /// Where the names that links point to stand, once one is asked for.
    marks: Option<HashMap<String, (usize, f64)>>,
    pen: Option<pen::Pen>,
}

fn layout_of(doc: &Document, cache: &mut LayoutCache) -> DocLayout {
    layout(doc, cache, &LayoutOptions { hide_deleted: true, output_page_refs: true, ..LayoutOptions::default() })
}

/// Reads the list of installed fonts. Before a sandbox that hides folders.
pub fn load_fonts() {
    FontDb::global().load_system_fonts();
}

fn is_old(bytes: &[u8]) -> bool {
    bytes.starts_with(&[0xd0, 0xcf, 0x11, 0xe0, 0xa1, 0xb1, 0x1a, 0xe1])
}

fn read(bytes: &[u8], password: Option<&str>) -> Result<Document, Error> {
    use wordcraft_docx::DocxError;
    if is_old(bytes) && !wordcraft_docx::is_encrypted(bytes) {
        if wordcraft_docbin::is_encrypted(bytes) && password.is_none() {
            return Err(Error::Password);
        }
        return wordcraft_docbin::read_with_password(bytes, password).map_err(|_| if password.is_some() { Error::Password } else { Error::Damaged });
    }
    if bytes.trim_ascii_start().starts_with(b"<") {
        return wordcraft_docx::read_xml(bytes).map_err(|_| Error::NotWord);
    }
    if !bytes.starts_with(b"PK") && !is_old(bytes) {
        return Err(Error::NotWord);
    }
    wordcraft_docx::read_with_password(bytes, password).map_err(|e| match e {
        DocxError::PasswordRequired | DocxError::WrongPassword => Error::Password,
        _ => Error::Damaged,
    })
}

impl Word {
    /// Opens a Word file: .docx and its kin, .doc, and Word's XML.
    ///
    /// # Errors
    /// What is wrong with it.
    pub fn open(bytes: &[u8], password: Option<&str>) -> Result<Self, Error> {
        let doc = read(bytes, password)?;
        let fonts: Vec<(Vec<u8>, String)> = wordcraft_docx::embedded_fonts(&doc).into_iter().map(|f| (f.data, f.name)).collect();
        if !fonts.is_empty() {
            FontDb::global().add_document_fonts(fonts);
        }
        let mut cache = LayoutCache::new();
        let pages = layout_of(&doc, &mut cache);
        if pages.pages.is_empty() {
            return Err(Error::Damaged);
        }
        let pen = pen::Pen::open(bytes, &doc, cache);
        Ok(Self { doc, pages, marks: None, pen })
    }

    #[must_use]
    pub fn count(&self) -> usize {
        self.pages.pages.len()
    }

    /// Width and height of a page in points.
    #[must_use]
    pub fn size(&self, page: usize) -> Option<(f64, f64)> {
        self.pages.pages.get(page).map(|p| (f64::from(p.w), f64::from(p.h)))
    }

    /// Draws a part of a page, `w` by `h` pixels. `place` takes points of the page to those pixels, as
    /// cairo's matrix does: xx, yx, xy, yy, x0, y0. What comes back is
    /// cairo's ARGB32: blue, green, red, alpha, premultiplied.
    #[must_use]
    pub fn draw(&self, page: usize, place: [f64; 6], w: u32, h: u32) -> Option<Vec<u8>> {
        let page = self.pages.pages.get(page)?;
        let options = RenderOptions { display: display(), ..RenderOptions::default() };
        let mut drawn = render_region(&self.doc, page, w, h, Affine::new(place), &options);
        if (drawn.width, drawn.height) != (w, h) {
            return None;
        }
        for pixel in drawn.pixels.as_chunks_mut::<4>().0 {
            pixel.swap(0, 2);
        }
        Some(drawn.pixels)
    }

    fn draws(&self, page: usize) -> Vec<Draw> {
        self.pages.pages.get(page).map(|p| page_display(&self.doc, p, &display())).unwrap_or_default()
    }

    #[doc(hidden)]
    pub fn raw(&self, page: usize) -> Vec<Draw> { self.draws(page) }

    /// What a page says: its characters in reading order, a box for each.
    #[must_use]
    pub fn letters(&self, page: usize) -> text::Letters {
        text::letters(&self.draws(page))
    }

    /// The places of the photos on a page.
    #[must_use]
    pub fn photos(&self, page: usize) -> Vec<Area> {
        text::photos(&self.draws(page))
    }

    /// The links of a page.
    pub fn links(&mut self, page: usize) -> Vec<Link> {
        let found = text::links(&self.draws(page));
        let mut out = Vec::new();
        for (area, to) in found {
            let goes = if let Some(name) = to.strip_prefix('#') {
                let marks = self.marks.get_or_insert_with(|| {
                    let at = |pos: &Pos| self.pages.caret(pos).map(|c| (c.page, f64::from(c.top)));
                    self.doc.bookmarks().into_iter().filter_map(|(name, pos)| Some((name, at(&pos)?))).collect()
                });
                let Some(&(page, down)) = marks.get(name) else { continue };
                Goes::Page(page, Some(down))
            } else {
                Goes::Address(to)
            };
            out.push(Link { area, goes });
        }
        out
    }

    /// The headings.
    #[must_use]
    pub fn outline(&self) -> Vec<Chapter> {
        let mut out = Vec::new();
        for (at, (block, level)) in self.doc.body.iter().zip(wordcraft_layout::outline::levels(&self.doc)).enumerate() {
            let Block::Para(para) = &**block else { continue };
            if level > 9 {
                continue;
            }
            let title: String = para.text.chars().map(|c| if c.is_whitespace() { ' ' } else { c }).filter(|c| *c != '\u{fffc}').collect();
            let title = title.trim();
            if title.is_empty() {
                continue;
            }
            let pos = Pos::new(StoryRef::Body, wordcraft_doc::Path::top(at), 0);
            out.push(Chapter {
                title: title.to_owned(),
                depth: u32::from(level) - 1,
                page: self.pages.caret(&pos).map(|c| (c.page, f64::from(c.top))),
            });
        }
        // The first level that is used is the top.
        let top = out.iter().map(|c| c.depth).min().unwrap_or(0);
        for c in &mut out {
            c.depth -= top;
        }
        out
    }
}

fn display() -> DisplayOptions {
    DisplayOptions { dim_header: false, markup: false, ..DisplayOptions::default() }
}

#[cfg(test)]
mod tests;
