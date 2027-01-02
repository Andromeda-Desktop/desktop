//! Text kept in another format, as a document: what a Word file brings in from a part of its own (`w:altChunk`), and what
//! is pasted. Web pages, also those saved as one file, and plain text.

use std::cell::{Cell, RefCell};
use std::collections::HashMap;
use std::sync::{Arc, Weak};

use craft_mime::{Body, Part, Resources};
use craft_wordmodel::{Block, Document, InlineObject, Paragraph, SectionProps};

/// How many bytes of pictures one page may copy out of its file.
const PICTURES: usize = 1 << 28;

/// What is inside one table in another, and no deeper.
const DEEPEST: usize = 64;

/// Is it a page saved as one file?
fn is_mht(bytes: &[u8]) -> bool {
    let head = String::from_utf8_lossy(bytes.get(..bytes.len().min(4096)).unwrap_or(bytes)).to_ascii_lowercase();
    head.starts_with("mime-version:") || head.starts_with("content-type: multipart/") || head.contains("\ncontent-type: multipart/related")
}

/// A part of a Word file in another format.
pub(crate) fn chunk(c: &craft_docx::AltChunk) -> Option<Document> {
    let full = c.content_type.to_ascii_lowercase();
    let kind = full.split(';').next().unwrap_or("").trim();
    let charset = full.split(';').skip(1).find_map(|p| p.trim().strip_prefix("charset=")).map(|v| v.trim_matches('"'));
    let ext = c.part.rsplit_once('.').map(|(_, e)| e.to_ascii_lowercase()).unwrap_or_default();
    let mut doc = if matches!(kind, "message/rfc822" | "application/x-mimearchive")
        || kind.starts_with("multipart/")
        || matches!(ext.as_str(), "mht" | "mhtml")
        || is_mht(c.bytes)
    {
        archive(c.bytes)
    } else if kind.contains("html") || matches!(ext.as_str(), "html" | "htm" | "xhtml") {
        craft_html::doc::import_page(&craft_html::doc::decode_as(c.bytes, charset), &|_| None)
    } else if kind == "text/plain" || ext == "txt" {
        plain(&craft_html::doc::decode_as(c.bytes, charset))
    } else {
        return None;
    };
    fit(&mut doc);
    Some(doc)
}

/// Plain text, a paragraph for each line.
fn plain(text: &str) -> Document {
    let text = text.replace("\r\n", "\n").replace('\r', "\n");
    let mut doc = Document::new();
    doc.body = text
        .split('\n')
        .map(|line| {
            let line: String = line.chars().filter(|c| !c.is_control() || *c == '\t').collect();
            Arc::new(Block::Para(Paragraph::with_text(&line, Default::default())))
        })
        .collect();
    doc
}

fn leaves<'a>(part: &'a Part, out: &mut Vec<&'a Part>) {
    match &part.body {
        Body::Data(_) => out.push(part),
        Body::Parts(parts) => parts.iter().for_each(|p| leaves(p, out)),
    }
}

fn held(part: &Part) -> &[u8] {
    match &part.body {
        Body::Data(b) => b,
        Body::Parts(_) => &[],
    }
}

/// A page saved as one file, with its pictures.
fn archive(bytes: &[u8]) -> Document {
    let message = craft_mime::parse(bytes, &craft_mime::Limits::DEFAULT);
    let mut parts = Vec::new();
    leaves(&message.root, &mut parts);
    let page = craft_mime::start_part(&message.root)
        .or_else(|| parts.iter().copied().find(|p| matches!(p.declared_media_type(), Some("text/html" | "application/xhtml+xml"))));
    let Some(page) = page else {
        let text = parts.iter().copied().find(|p| p.declared_media_type().unwrap_or("text/plain") == "text/plain").map_or(&[][..], held);
        return plain(&craft_html::doc::decode(text));
    };
    let html = craft_html::doc::decode_as(held(page), page.content_type.get("charset"));
    let pictures = Pictures {
        parts: Resources::of(&message.root),
        base: page.content_location().unwrap_or(""),
        loaded: RefCell::default(),
        left: Cell::new(PICTURES),
    };
    craft_html::doc::import_page(&html, &|name| pictures.load(name))
}

/// The pictures of a page, each copied once however often the page shows it, and none past the budget.
struct Pictures<'a> {
    parts: Resources<'a>,
    base: &'a str,
    loaded: RefCell<HashMap<*const Part, Weak<Vec<u8>>>>,
    left: Cell<usize>,
}

impl Pictures<'_> {
    fn load(&self, name: &str) -> Option<Arc<Vec<u8>>> {
        let part = self.parts.find(name.trim(), self.base)?;
        let data = held(part);
        // Each showing counts, also of a picture that is here already: the document may copy it.
        self.left.set(self.left.get().checked_sub(data.len())?);
        let key: *const Part = part;
        let mut loaded = self.loaded.borrow_mut();
        if let Some(kept) = loaded.get(&key).and_then(Weak::upgrade) {
            return Some(kept);
        }
        let copy = Arc::new(data.to_vec());
        loaded.insert(key, Arc::downgrade(&copy));
        Some(copy)
    }
}

/// Pictures wider than the text made as wide as it.
fn fit(doc: &mut Document) {
    let most = SectionProps::default().text_width();
    for b in &mut doc.body {
        fit_block(Arc::make_mut(b), most, 0);
    }
}

fn fit_block(b: &mut Block, most: f32, depth: usize) {
    match b {
        Block::Para(p) => {
            for o in &mut p.objects {
                if let InlineObject::Image { w, h, float, .. } = o
                    && float.wrap == craft_wordmodel::para::Wrap::Inline
                    && w.is_finite()
                    && *w > most
                {
                    *h = (*h * (most / *w)).max(1.0);
                    *w = most;
                }
            }
        }
        Block::Table(t) if depth < DEEPEST => {
            for row in &mut t.rows {
                for cell in &mut row.cells {
                    for b in &mut cell.blocks {
                        fit_block(Arc::make_mut(b), most, depth + 1);
                    }
                }
            }
        }
        _ => {}
    }
}
