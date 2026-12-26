//! Hide: what a page says that people hide, and the copy without it. The engine takes the words out, and poppler, which
//! shares no code with it, reads the copy to see that they are gone.

use crate::copy::{CLEAN, Copying, drawn};
use crate::decode::{Pdf, letters, paint, push_rect, sealed, words};
use crate::edit::{Reader, len, read_body};
use crate::old::Old;
use crate::proto::{ERR_BAD_REQUEST, ERR_DECODE, ERR_RANGE, Msg, OP_COPY_HIDDEN, OP_HIDE_FOUND};
use crate::select::{Area, Letters};
use crate::turn::Turn;
use andromeda_pdf::doc::Doc;
use andromeda_pdf::hide::{self, Area as Place};
use andromeda_pdf::qpdf::{Protect, Write as How};
use andromeda_pdf::spell::Like;
use andromeda_pdf::{copy, finds};
use rustix::fd::OwnedFd;
use std::collections::{BTreeMap, BTreeSet};

/// Finds on one page, and places in one document.
const MOST_FINDS: usize = 4096;
const MOST_PLACES: usize = 1 << 16;
/// The kind of a find that is the first of the words asked for; those after it count on.
const ASKED: u32 = 256;
/// Added to it for another spelling of those words, and for one that may be another name.
const SPELLED: u32 = 0x1_0000;
const MAYBE: u32 = 0x2_0000;

/// The words in the boxes of a form and those typed onto the page: poppler reads only the page.
pub(crate) fn over(doc: &Doc, index: usize) -> Option<Letters> {
    let page = *doc.pages().get(index)?;
    let all = andromeda_pdf::letters::letters(doc, &page);
    let from = *all.marks.first()?;
    let (mut text, mut boxes) = (String::new(), Vec::<Area>::new());
    let mut last: Option<(f64, f64)> = None;
    for (i, letter) in all.all.iter().enumerate().skip(from) {
        if letter.hidden {
            continue;
        }
        let far = last.map(|(x, y)| ((letter.x - x).abs(), (letter.y - y).abs()));
        if all.marks.contains(&i) || far.is_some_and(|(_, y)| y > 0.5 * letter.size) {
            text.push('\n');
            boxes.push([0.0; 4]);
        } else if far.is_some_and(|(x, _)| x > 0.18 * letter.size) {
            text.push(' ');
            boxes.push([0.0; 4]);
        }
        last = Some((letter.x + letter.dx, letter.y + letter.dy));
        for c in all.says(letter).chars() {
            text.push(c);
            boxes.push([letter.x.min(letter.x + letter.dx), letter.y - 0.9 * letter.size, letter.x.max(letter.x + letter.dx), letter.y + 0.25 * letter.size]);
        }
    }
    Letters::new(&text, boxes)
}

/// What the letters in an area say, a space between lines.
fn said(page: &Letters, area: Area) -> String {
    let mut out = String::new();
    for (i, c) in page.chars().iter().enumerate() {
        let [x0, y0, x1, y1] = page.area(i);
        let (x, y) = (f64::midpoint(x0, x1), f64::midpoint(y0, y1));
        if x1 > x0 && x > area[0] && x < area[2] && y > area[1] && y < area[3] {
            out.push(*c);
        } else if c.is_whitespace() && !out.ends_with(' ') && !out.is_empty() {
            out.push(' ');
        }
    }
    out.trim().to_owned()
}

impl Pdf {
    /// # Errors
    /// `ERR_RANGE` for a page past the end, `ERR_BAD_REQUEST` for words that are not UTF-8.
    pub fn finds(&mut self, index: u32, words: &[u8]) -> Result<(Msg, Option<OwnedFd>), u32> {
        let words = std::str::from_utf8(words).map_err(|_| ERR_BAD_REQUEST)?.trim();
        let asked = || words.lines().zip(ASKED..);
        let page = self.page(index)?;
        let own = self.letters(index)?.map(|(letters, _)| letters);
        let marked = if page.annot_mapping().is_empty() { None } else { over(self.engine()?, index as usize) };
        // Words in a picture of a page are not found.
        let silent = own.iter().chain(&marked).all(|l| l.chars().iter().all(|c| c.is_whitespace()));
        let picture = silent && !page.image_mapping().is_empty();
        let (mut heads, mut rects, mut texts) = (Vec::new(), Vec::new(), Vec::new());
        let mut count = 0;
        for read in own.iter().chain(&marked) {
            let found: Vec<(u32, std::ops::Range<usize>)> = if words.is_empty() {
                finds::finds(read.chars()).into_iter().map(|f| (f.kind as u32, f.at)).collect()
            } else {
                let like = |l: Like, kind| (kind + if l.sure { SPELLED } else { MAYBE }, l.at);
                asked()
                    .flat_map(|(words, kind)| {
                        let same = read.places(words, true).into_iter().map(move |at| (kind, at));
                        same.chain(read.likes(words).into_iter().map(move |l| like(l, kind)))
                    })
                    .collect()
            };
            for (kind, at) in found.into_iter().take(MOST_FINDS - count) {
                let text = read.text(at.clone());
                let areas = read.tight(at);
                if areas.is_empty() {
                    continue;
                }
                count += 1;
                for v in [kind, u32::try_from(areas.len()).unwrap_or(0), len(&text)] {
                    heads.extend_from_slice(&v.to_le_bytes());
                }
                for [x0, y0, x1, y1] in areas {
                    push_rect(&mut rects, x0, y0, x1, y1);
                }
                texts.extend_from_slice(text.as_bytes());
            }
        }
        heads.extend(rects);
        heads.extend(texts);
        let fd = if count > 0 { Some(sealed("preview-hide", &heads)?) } else { None };
        Ok((Msg::new(OP_HIDE_FOUND, index, u32::try_from(count).unwrap_or(0), picture.into(), 0), fd))
    }
}

/// A picture of the file that only poppler can open, one pixel to a point.
fn picture(bytes: &[u8], w: usize, h: usize) -> Option<(usize, usize, Vec<u8>)> {
    let page = drawn(bytes, None).ok()?.page(0)?;
    let mut surface = paint(&page, Turn::default(), 1.0, 0, 0, u32::try_from(w).ok()?, u32::try_from(h).ok()?).ok()?;
    let stride = usize::try_from(surface.stride()).ok()?;
    let data = surface.data().ok()?;
    let mut out = Vec::with_capacity(w * h * 3);
    for row in data.chunks_exact(stride) {
        out.extend(row[..w * 4].as_chunks::<4>().0.iter().flat_map(|p| [p[2], p[1], p[0]]));
    }
    Some((w, h, out))
}

/// A document's words, page by page, as poppler reads them and from the boxes over them.
struct Read {
    old: Old,
    pages: BTreeMap<usize, Vec<Letters>>,
}

impl Read {
    fn new(now: &poppler::Document, engine: &Doc) -> Self {
        let mut out = Self { old: Old::default(), pages: BTreeMap::new() };
        for index in 0..now.n_pages() {
            let (Some(page), Ok(i)) = (now.page(index), usize::try_from(index)) else { continue };
            let own = letters(&page, &mut out.old, || words(engine, index.unsigned_abs())).map(|(letters, _)| letters);
            let marked = if page.annot_mapping().is_empty() { None } else { over(engine, i) };
            out.pages.insert(i, own.into_iter().chain(marked).collect());
        }
        out
    }

    fn page(&self, index: usize) -> &[Letters] {
        self.pages.get(&index).map_or(&[], Vec::as_slice)
    }

    /// Likely other spellings of these words, on all pages.
    fn likes(&self, words: &[String]) -> usize {
        self.pages.values().flatten().map(|l| words.iter().flat_map(|w| l.likes(w)).map(|l| l.at.start).collect::<BTreeSet<_>>().len()).sum()
    }

    fn count(&self, index: usize, words: &str) -> usize {
        self.page(index).iter().map(|l| l.places(words, false).len()).sum()
    }
}

impl Copying {
    /// Makes the copy without these places, reads it, and keeps it to be saved only when nothing of them is left.
    ///
    /// # Errors
    /// `ERR_BAD_REQUEST` for a malformed body, `ERR_RANGE` when there is nothing to hide, `ERR_DECODE` when the copy
    /// cannot be made.
    pub fn hide(&mut self, fd: Option<OwnedFd>) -> Result<Msg, u32> {
        self.made = Vec::new();
        let body = read_body(fd)?;
        let mut r = Reader { bytes: &body };
        let clean = r.u32()? & u32::from(CLEAN) != 0;
        let mut places = Vec::new();
        while !r.bytes.is_empty() {
            if places.len() == MOST_PLACES {
                return Err(ERR_BAD_REQUEST);
            }
            let (page, words) = (r.u32()? as usize, r.u32()? == 1);
            places.push(Place { page, rect: [r.f64()?, r.f64()?, r.f64()?, r.f64()?], words });
        }
        let mut doc = Doc::open(self.bytes.clone(), b"").map_err(|_| ERR_DECODE)?;
        let before = Read::new(&self.now, &doc);
        let texts: Vec<String> = places
            .iter()
            .map(|place| before.page(place.page).iter().map(|l| said(l, place.rect)).find(|t| !t.is_empty()).unwrap_or_default())
            .collect();
        let known: Vec<String> = places.iter().zip(&texts).filter(|(p, _)| p.words).map(|(_, t)| t.clone()).collect();
        let done = hide::hide(&mut doc, &places, &known, &mut picture).ok_or(ERR_RANGE)?;
        if clean {
            copy::clean(&mut doc);
        }
        let made = doc.save_whole(&How { pack: true, protect: Protect::Open }).map_err(|_| ERR_DECODE)?;
        let then = drawn(&made, None)?;
        let read = Doc::open(made.clone(), b"").map_err(|_| ERR_DECODE)?;
        if then.n_pages() != self.now.n_pages() {
            return Err(ERR_DECODE);
        }
        let after = Read::new(&then, &read);

        // How often each of the hidden words was to go from each page.
        let mut gone: BTreeMap<(usize, String), usize> = BTreeMap::new();
        let mut left = 0;
        for (place, text) in places.iter().zip(texts) {
            if place.words {
                for word in hide::telling(&[text]) {
                    *gone.entry((place.page, word)).or_default() += 1;
                }
            } else {
                // Only a sign that takes no room can stay behind there.
                let inner = [place.rect[0] + 1.0, place.rect[1] + 1.0, place.rect[2] - 1.0, place.rect[3] - 1.0];
                left += usize::from(after.page(place.page).iter().any(|l| said(l, inner).chars().any(char::is_alphanumeric)));
            }
        }
        let mut words: Vec<String> = Vec::new();
        for ((page, word), times) in &gone {
            let (had, has) = (before.count(*page, word), after.count(*page, word));
            left += has.saturating_sub(had.saturating_sub(*times));
            if !words.contains(word) {
                words.push(word.clone());
            }
        }
        left += hide::told(&read, &words);
        let stay: usize = words.iter().map(|w| after.pages.keys().map(|p| after.count(*p, w)).sum::<usize>()).sum();
        let other = after.likes(&words);
        if left == 0 {
            self.made = made;
        }
        let small = |v: usize| u32::try_from(v).unwrap_or(u32::MAX);
        Ok(Msg { op: OP_COPY_HIDDEN, a: small(done.boxes), b: small(other), c: small(left), d: small(stay), e: small(done.fonts) })
    }
}
