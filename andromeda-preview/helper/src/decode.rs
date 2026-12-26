//! Decoders the helper runs inside its sandbox. Each returns a sealed memfd the window maps read-only.

use crate::proto::{
    ERR_BAD_REQUEST, ERR_BINARY, ERR_DECODE, ERR_RANGE, ERR_TOO_LARGE, KIND_PDF, LINK_PAGE, LINK_URI, Msg, OP_FIND_REPLY, OP_INFO_REPLY, OP_LINKS_REPLY, OP_OUTLINE_REPLY,
    OP_PAGE, OP_SELECT_REPLY, OP_SIZES_REPLY, OP_TEXT_REPLY, MAX_SIZES, SELECT_GLYPH, SELECT_LINE, SELECT_WORD,
};
use crate::paper::Paper;
use crate::old::Old;
use crate::select::{Area, Letters, Unit};
use crate::turn::Turn;
use rustix::fd::OwnedFd;
use rustix::fs::{MemfdFlags, SealFlags};
use std::cell::RefCell;
use std::collections::HashMap;
use std::fs::File;
use std::io::{Read, Seek, Write};

/// Text preview reads at most this much (docs/search.md §5).
pub const TEXT_LIMIT: usize = 1 << 20;
/// A NUL in this prefix marks the file as binary.
const BINARY_PROBE: usize = 8192;
pub const MAX_WIDTH: u32 = 8192;
pub const MAX_HEIGHT: u32 = 16384;
/// A tile is at most this many pixels on a side.
pub const MAX_TILE: u32 = 2048;
/// The widest page a tile may come from (8 x zoom of a wide page on a 2x display).
pub const MAX_TILE_SCALE_WIDTH: u32 = 65536;

/// A picture that fills more of its page than this is a scan: it is the page.
const SCAN: f64 = 0.85;
/// Pixels per point of the drawing that tells photos from charts.
const PROBE_SCALE: f64 = 0.5;

/// Draws the `w` x `h` part at (`x`, `y`) of the turned `page` at `scale` pixels per point, on white.
pub(crate) fn paint(page: &poppler::Page, turn: Turn, scale: f64, x: u32, y: u32, w: u32, h: u32) -> Result<cairo::ImageSurface, u32> {
    let wi = i32::try_from(w).map_err(|_| ERR_TOO_LARGE)?;
    let hi = i32::try_from(h).map_err(|_| ERR_TOO_LARGE)?;
    let surface = cairo::ImageSurface::create(cairo::Format::ARgb32, wi, hi).map_err(|_| ERR_DECODE)?;
    {
        let cr = cairo::Context::new(&surface).map_err(|_| ERR_DECODE)?;
        cr.set_source_rgb(1.0, 1.0, 1.0);
        cr.paint().map_err(|_| ERR_DECODE)?;
        cr.translate(-f64::from(x), -f64::from(y));
        cr.scale(scale, scale);
        cr.transform(turn.matrix(page.size()));
        page.render(&cr);
    }
    surface.flush();
    Ok(surface)
}

/// `area` (points) in the pixels of a `w` x `h` drawing at `scale` that starts at (`x`, `y`).
#[allow(clippy::cast_possible_truncation, clippy::cast_sign_loss)]
fn pixels(area: [f64; 4], scale: f64, x: u32, y: u32, w: u32, h: u32) -> crate::paper::Area {
    let at = |v: f64, from: u32, len: u32| (v * scale - f64::from(from)).round().clamp(0.0, f64::from(len)) as usize;
    [at(area[0], x, w), at(area[1], y, h), at(area[2], x, w), at(area[3], y, h)]
}

/// The places of the photos on `page` in points, origin top left. Charts, small drawings and scanned pages are none.
#[allow(unsafe_code)]
fn photos(page: &poppler::Page) -> Vec<[f64; 4]> {
    use glib::translate::ToGlibPtr;
    let (pw, ph) = page.size();
    let mappings = page.image_mapping();
    if mappings.is_empty() || pw <= 0.0 || ph <= 0.0 {
        return Vec::new();
    }
    #[allow(clippy::cast_possible_truncation, clippy::cast_sign_loss)]
    let side = |points: f64| (points * PROBE_SCALE).ceil().clamp(1.0, f64::from(MAX_TILE)) as u32;
    let (w, h) = (side(pw), side(ph));
    let Ok(mut probe) = paint(page, Turn::default(), PROBE_SCALE, 0, 0, w, h) else { return Vec::new() };
    let Ok(stride) = usize::try_from(probe.stride()) else { return Vec::new() };
    let Ok(data) = probe.data() else { return Vec::new() };
    let mut found = Vec::new();
    for mapping in mappings.iter().take(MAX_RECTS) {
        let raw: *const poppler::ffi::PopplerImageMapping = mapping.to_glib_none().0;
        // SAFETY: `mapping` owns a valid PopplerImageMapping.
        let area = unsafe { (*raw).area };
        let area = [
            area.x1.min(area.x2).max(0.0),
            area.y1.min(area.y2).max(0.0),
            area.x1.max(area.x2).min(pw),
            area.y1.max(area.y2).min(ph),
        ];
        let covers = (area[2] - area[0]).max(0.0) * (area[3] - area[1]).max(0.0) / (pw * ph);
        if covers < SCAN && crate::paper::is_photo(&data, stride, pixels(area, PROBE_SCALE, 0, 0, w, h)) {
            found.push(area);
        }
    }
    found
}
/// Hits per page and selection rects per reply; a page with more is cut there.
pub const MAX_RECTS: usize = 4096;
/// The largest thumbnail side (freedesktop x-large is 512, xx-large 1024).
pub const MAX_THUMBNAIL: u32 = 1024;

pub(crate) fn sealed(name: &str, bytes: &[u8]) -> Result<OwnedFd, u32> {
    sealed_with(name, bytes, SealFlags::SHRINK | SealFlags::GROW | SealFlags::WRITE | SealFlags::SEAL)
}

/// A frame for wl_shm: the compositor maps a shm pool writable, which a write seal forbids. The size seals stay, so
/// the buffer cannot shrink under the compositor's mapping.
pub(crate) fn sealed_frame(name: &str, bytes: &[u8]) -> Result<OwnedFd, u32> {
    sealed_with(name, bytes, SealFlags::SHRINK | SealFlags::GROW | SealFlags::SEAL)
}

/// Writes a later frame of the same size into a released `sealed_frame` memfd.
pub(crate) fn rewrite_frame(fd: OwnedFd, bytes: &[u8]) -> Result<OwnedFd, u32> {
    let mut file = File::from(fd);
    file.rewind().map_err(|_| ERR_DECODE)?;
    file.write_all(bytes).map_err(|_| ERR_DECODE)?;
    Ok(OwnedFd::from(file))
}

fn sealed_with(name: &str, bytes: &[u8], seals: SealFlags) -> Result<OwnedFd, u32> {
    let fd = rustix::fs::memfd_create(name, MemfdFlags::CLOEXEC | MemfdFlags::ALLOW_SEALING).map_err(|_| ERR_DECODE)?;
    let mut file = File::from(fd);
    file.write_all(bytes).map_err(|_| ERR_DECODE)?;
    let fd = OwnedFd::from(file);
    rustix::fs::fcntl_add_seals(&fd, seals).map_err(|_| ERR_DECODE)?;
    Ok(fd)
}

pub struct Text {
    pub text: String,
    pub truncated: bool,
}

/// Reads the first `TEXT_LIMIT` bytes as UTF-8 (invalid sequences become U+FFFD).
///
/// # Errors
/// `ERR_BINARY` for a file with a NUL byte near its start, `ERR_DECODE` for a read error.
pub fn read_text(file: &mut File) -> Result<Text, u32> {
    let mut bytes = Vec::with_capacity(64 * 1024);
    file.rewind().map_err(|_| ERR_DECODE)?;
    file.take(TEXT_LIMIT as u64 + 1).read_to_end(&mut bytes).map_err(|_| ERR_DECODE)?;
    let truncated = bytes.len() > TEXT_LIMIT;
    bytes.truncate(TEXT_LIMIT);
    if bytes[..bytes.len().min(BINARY_PROBE)].contains(&0) {
        return Err(ERR_BINARY);
    }
    let mut text = String::from_utf8_lossy(&bytes).into_owned();
    // Lossy decoding grows each invalid byte to 3, and the limit may split the last character.
    let fits = text.floor_char_boundary(TEXT_LIMIT);
    let cut = truncated || fits < text.len();
    text.truncate(fits);
    if truncated && text.ends_with(char::REPLACEMENT_CHARACTER) {
        text.pop();
    }
    Ok(Text { text, truncated: cut })
}

/// # Errors
/// See [`read_text`].
pub fn text_reply(file: &mut File) -> Result<(Msg, OwnedFd), u32> {
    let text = read_text(file)?;
    let len = u32::try_from(text.text.len()).map_err(|_| ERR_TOO_LARGE)?;
    let fd = sealed("preview-text", text.text.as_bytes())?;
    Ok((Msg::new(OP_TEXT_REPLY, len, u32::from(text.truncated), 0, 0), fd))
}

pub struct Pdf {
    pub(crate) doc: poppler::Document,
    /// The file and what opened it, until the first change; then the engine holds the document (`edit.rs`).
    file: File,
    password: Vec<u8>,
    engine: Option<andromeda_pdf::Doc>,
    /// The pages the window knows: what they are and how they show.
    pub(crate) known: Vec<andromeda_pdf::doc::Page>,
    /// For `OP_PAGES_OUT`.
    pub(crate) picked: Vec<usize>,
    pub(crate) seals: Vec<andromeda_pdf::seal::Seal>,
    /// The scans that are being made and those that wait.
    pub(crate) scans: crate::scans::Scans,
    /// For `OP_SEAL_OUT`.
    pub(crate) look: Option<crate::seal::Look>,
    /// The page that Edit works on.
    pub(crate) open: Option<crate::page_edit::Open>,
    paper: Paper,
    /// The photos of the pages drawn on another paper than white, by page.
    pub(crate) photos: HashMap<u32, Vec<[f64; 4]>>,
    /// Of the page a selection was last asked for; none in it when poppler cannot say.
    letters: RefCell<Option<(u32, Option<Letters>)>>,
    /// Which of its fonts store Nepali as Latin letters.
    pub(crate) old: RefCell<Old>,
}

impl Drop for Pdf {
    fn drop(&mut self) {
        self.password.fill(0);
        std::hint::black_box(&self.password);
    }
}

fn centi_points(v: f64) -> u32 {
    // Page sizes are positive and far below u32::MAX / 100 points.
    #[allow(clippy::cast_possible_truncation, clippy::cast_sign_loss)]
    let out = (v * 100.0).round().clamp(0.0, f64::from(u32::MAX)) as u32;
    out
}

#[allow(clippy::cast_possible_truncation)]
/// The 0-based page a link dest names, looking a named dest up in `doc`.
///
/// # Safety
/// `doc` is a live document and `dest` null or a dest of it.
#[allow(unsafe_code)]
unsafe fn dest_page(doc: *mut poppler::ffi::PopplerDocument, dest: *mut poppler::ffi::PopplerDest) -> Option<u32> {
    use poppler::ffi;
    if dest.is_null() {
        return None;
    }
    // SAFETY: the caller's contract; a dest found by name is ours to free.
    let page_num = unsafe {
        if (*dest).type_ == ffi::POPPLER_DEST_NAMED {
            if (*dest).named_dest.is_null() {
                return None;
            }
            let found = ffi::poppler_document_find_dest(doc, (*dest).named_dest);
            if found.is_null() {
                return None;
            }
            let n = (*found).page_num;
            ffi::poppler_dest_free(found);
            n
        } else {
            (*dest).page_num
        }
    };
    // poppler numbers pages from 1.
    u32::try_from(page_num).ok().and_then(|n| n.checked_sub(1))
}

/// Outline entries and nesting kept from a file; an outline past these is cut.
const MAX_OUTLINE: u32 = 4096;
const MAX_OUTLINE_DEPTH: u32 = 32;

#[derive(Default)]
struct Outline {
    rows: Vec<u8>,
    titles: Vec<u8>,
    count: u32,
}

impl Outline {
    /// Adds `iter` and its siblings after it, each followed by its children.
    #[allow(unsafe_code)]
    fn walk(&mut self, doc: *mut poppler::ffi::PopplerDocument, iter: &mut poppler::IndexIter, depth: u32) {
        use glib::translate::ToGlibPtrMut;
        use poppler::ffi;
        loop {
            if self.count >= MAX_OUTLINE {
                return;
            }
            let raw: *mut ffi::PopplerIndexIter = iter.to_glib_none_mut().0;
            // SAFETY: `raw` is a live iterator; the action it returns is ours to free, and its title and dest live
            // until then.
            unsafe {
                let action = ffi::poppler_index_iter_get_action(raw);
                if !action.is_null() {
                    let title = (*action).any.title;
                    let title = if title.is_null() { &[][..] } else { std::ffi::CStr::from_ptr(title).to_bytes() };
                    let page = if (*action).type_ == ffi::POPPLER_ACTION_GOTO_DEST {
                        dest_page(doc, (*action).goto_dest.dest)
                    } else {
                        None
                    };
                    if let Ok(len) = u32::try_from(title.len()) {
                        for v in [depth, page.unwrap_or(u32::MAX), len] {
                            self.rows.extend_from_slice(&v.to_le_bytes());
                        }
                        self.titles.extend_from_slice(title);
                        self.count += 1;
                    }
                    ffi::poppler_action_free(action);
                }
            }
            if depth < MAX_OUTLINE_DEPTH
                && let Some(mut child) = iter.child()
            {
                self.walk(doc, &mut child, depth + 1);
            }
            if !iter.next() {
                return;
            }
        }
    }
}

pub(crate) fn push_rect(out: &mut Vec<u8>, x0: f64, y0: f64, x1: f64, y1: f64) {
    for v in [x0, y0, x1, y1] {
        out.extend_from_slice(&(v as f32).to_le_bytes());
    }
}

/// The page's letters in reading order, and whether they are read from an old Nepali font.
#[allow(unsafe_code)]
pub(crate) fn letters(page: &poppler::Page, old: &mut Old) -> Option<(Letters, bool)> {
    use glib::translate::ToGlibPtr;
    use poppler::ffi;
    let text = page.text()?;
    let mut list = std::ptr::null_mut();
    let mut count = 0;
    // SAFETY: page is alive; on success the list holds `count` rectangles and is ours to free.
    let boxes: Vec<Area> = unsafe {
        if ffi::poppler_page_get_text_layout(page.to_glib_none().0, &raw mut list, &raw mut count) == 0 || list.is_null() {
            return None;
        }
        let boxes = std::slice::from_raw_parts(list, count as usize)
            .iter()
            .map(|r| [r.x1.min(r.x2), r.y1.min(r.y2), r.x1.max(r.x2), r.y1.max(r.y2)])
            .collect();
        glib::ffi::g_free(list.cast());
        boxes
    };
    let codes: Vec<char> = text.chars().collect();
    if codes.len() == boxes.len()
        && let Some(shown) = old.read(&codes, &boxes, &runs(page, codes.len()))
    {
        return Some((Letters::new(&shown.text, shown.boxes)?.joined(shown.starts), true));
    }
    let (codes, boxes) = whole_words(codes, boxes);
    Some((Letters::new(&codes.iter().collect::<String>(), boxes)?, false))
}

/// The scripts of India and Nepal.
fn indic(c: char) -> bool {
    ('\u{900}'..'\u{e00}').contains(&c)
}

/// Whether it stands on, under or beside a letter of theirs.
fn sign(c: char) -> bool {
    indic(c) && matches!(u32::from(c) % 0x80, 0x00..=0x03 | 0x3a..=0x3c | 0x3e..=0x4f | 0x55..=0x57 | 0x62 | 0x63)
}

/// Takes out the spaces that poppler reads into words: most vowel signs have no width of their own, so the letter after one
/// seems to begin a new word ("हरे क"). A real space is about twice as wide as the widest of these.
fn whole_words(codes: Vec<char>, boxes: Vec<Area>) -> (Vec<char>, Vec<Area>) {
    const NARROW: f64 = 0.105; // of the line's height: up to 0.08 inside words, from 0.13 on between them
    if codes.len() != boxes.len() || !codes.iter().any(|c| sign(*c)) {
        return (codes, boxes);
    }
    let false_space = |i: usize| {
        let [x0, y0, x1, y1] = boxes[i];
        codes[i] == ' ' && i > 0 && codes.get(i + 1).is_some_and(|c| indic(*c)) && indic(codes[i - 1]) && y1 > y0 && x1 - x0 < NARROW * (y1 - y0)
    };
    (0..codes.len()).filter(|i| !false_space(*i)).map(|i| (codes[i], boxes[i])).unzip()
}

/// The font's name for each run of the page's letters, without the mark of one whose unused letters were left out.
#[allow(unsafe_code)]
fn runs(page: &poppler::Page, letters: usize) -> Vec<(String, std::ops::Range<usize>)> {
    use glib::translate::{Stash, ToGlibPtr};
    let run = |part: poppler::TextAttributes| {
        let held: Stash<*mut poppler::ffi::PopplerTextAttributes, _> = part.to_glib_none();
        // SAFETY: `held` keeps the record alive, and its name is null or a string that it owns.
        let (name, from, last) = unsafe {
            let raw = &*held.0;
            let name = (!raw.font_name.is_null()).then(|| std::ffi::CStr::from_ptr(raw.font_name).to_string_lossy().into_owned());
            (name?, usize::try_from(raw.start_index).ok()?, usize::try_from(raw.end_index).ok()?)
        };
        let to = (last + 1).min(letters);
        (from < to).then(|| (name.rsplit('+').next().unwrap_or(&name).to_owned(), from..to))
    };
    page.text_attributes().into_iter().filter_map(run).collect()
}

impl Pdf {
    /// The engine, opened on first use.
    pub(crate) fn engine(&mut self) -> Result<&mut andromeda_pdf::Doc, u32> {
        if self.engine.is_none() {
            let engine = crate::edit::open_engine(&self.file, &self.password, self.doc.n_pages())?;
            self.known = engine.pages().to_vec();
            self.engine = Some(engine);
        }
        self.engine.as_mut().ok_or(ERR_DECODE)
    }

    /// poppler opens what the engine holds now.
    pub(crate) fn reload(&mut self) -> Result<(), u32> {
        let bytes = glib::Bytes::from_owned(self.engine()?.current());
        self.doc = poppler::Document::from_bytes(&bytes, None).map_err(|_| ERR_DECODE)?;
        self.letters.take();
        self.open = None;
        Ok(())
    }

    /// Whether any page has something to fill in.
    pub(crate) fn has_form(&self) -> bool {
        self.engine.is_some() || (0..self.doc.n_pages()).filter_map(|i| self.doc.page(i)).any(|p| !p.form_field_mapping().is_empty())
    }

    pub(crate) fn page(&self, index: u32) -> Result<poppler::Page, u32> {
        i32::try_from(index)
            .ok()
            .filter(|&i| i < self.doc.n_pages())
            .and_then(|i| self.doc.page(i))
            .ok_or(ERR_RANGE)
    }

    pub(crate) fn set_paper(&mut self, paper: Paper) {
        self.paper = paper;
    }

    /// The `w` x `h` part at (`x`, `y`) of the turned `page` at `scale` pixels per point, on the paper, in a sealed memfd.
    #[allow(clippy::too_many_arguments)]
    fn draw(&mut self, page: &poppler::Page, (index, turn): (u32, Turn), scale: f64, x: u32, y: u32, w: u32, h: u32) -> Result<(Msg, OwnedFd), u32> {
        let mut surface = paint(page, turn, scale, x, y, w, h)?;
        let stride = u32::try_from(surface.stride()).map_err(|_| ERR_DECODE)?;
        let mut data = surface.data().map_err(|_| ERR_DECODE)?;
        if self.paper != Paper::White {
            let photos = self.photos.entry(index).or_insert_with(|| photos(page));
            let keep: Vec<_> = photos.iter().map(|&area| pixels(turn.area(area, page.size()), scale, x, y, w, h)).collect();
            self.paper.apply(&mut data, stride as usize, w as usize, &keep);
        }
        let fd = sealed("preview-page", &data)?;
        Ok((Msg::new(OP_PAGE, index, w, h, stride), fd))
    }

    /// The links of page `index` that go to a page of this document or to a URI; no fd when there is none.
    ///
    /// # Errors
    /// `ERR_RANGE` for a page past the end.
    #[allow(unsafe_code)]
    pub fn links(&self, index: u32) -> Result<(Msg, Option<OwnedFd>), u32> {
        use glib::translate::ToGlibPtr;
        use poppler::ffi;
        let page = self.page(index)?;
        let (_, height) = page.size();
        let doc: *mut ffi::PopplerDocument = self.doc.to_glib_none().0;
        let mut records = Vec::new();
        let mut uris = Vec::new();
        for mapping in page.link_mapping().iter().take(MAX_RECTS) {
            let raw: *const ffi::PopplerLinkMapping = mapping.to_glib_none().0;
            // SAFETY: `mapping` owns a valid PopplerLinkMapping; its action, when set, is a PopplerAction whose
            // `type_` names the union member, and the dest and URI pointers it holds live as long as it.
            let target = unsafe {
                let action = (*raw).action;
                if action.is_null() {
                    continue;
                }
                match (*action).type_ {
                    ffi::POPPLER_ACTION_GOTO_DEST => dest_page(doc, (*action).goto_dest.dest).map(|p| (LINK_PAGE, p, None)),
                    ffi::POPPLER_ACTION_URI if !(*action).uri.uri.is_null() => {
                        let uri = std::ffi::CStr::from_ptr((*action).uri.uri).to_bytes().to_vec();
                        u32::try_from(uri.len()).ok().map(|n| (LINK_URI, n, Some(uri)))
                    }
                    _ => None,
                }
            };
            let Some((kind, value, uri)) = target else { continue };
            // SAFETY: as above.
            let area = unsafe { (*raw).area };
            // poppler reports areas with the origin at the bottom left of the page.
            push_rect(&mut records, area.x1, height - area.y2, area.x2, height - area.y1);
            records.extend_from_slice(&kind.to_le_bytes());
            records.extend_from_slice(&value.to_le_bytes());
            uris.extend(uri.unwrap_or_default());
        }
        let count = u32::try_from(records.len() / 24).unwrap_or(0);
        records.extend(uris);
        let fd = if count > 0 { Some(sealed("preview-links", &records)?) } else { None };
        Ok((Msg::new(OP_LINKS_REPLY, index, count, 0, 0), fd))
    }

    /// The document outline in reading order; no fd when there is none.
    ///
    /// # Errors
    /// `ERR_DECODE` when the reply cannot be written.
    #[allow(unsafe_code)]
    pub fn outline(&self) -> Result<(Msg, Option<OwnedFd>), u32> {
        use glib::translate::{FromGlibPtrFull, ToGlibPtr};
        let doc: *mut poppler::ffi::PopplerDocument = self.doc.to_glib_none().0;
        // SAFETY: `doc` is live; a null iterator (no outline) becomes None.
        let root: Option<poppler::IndexIter> =
            unsafe { FromGlibPtrFull::from_glib_full(poppler::ffi::poppler_index_iter_new(doc)) };
        let mut out = Outline::default();
        if let Some(mut iter) = root {
            out.walk(doc, &mut iter, 0);
        }
        let fd = if out.count > 0 {
            out.rows.extend(out.titles);
            Some(sealed("preview-outline", &out.rows)?)
        } else {
            None
        };
        Ok((Msg::new(OP_OUTLINE_REPLY, 0, out.count, 0, 0), fd))
    }

    /// The places of `query` on page `index`, top left origin; no fd when there is none.
    ///
    /// # Errors
    /// `ERR_RANGE` for a page past the end, `ERR_BAD_REQUEST` for an empty or non-UTF-8 query.
    pub fn find(&self, index: u32, query: &[u8]) -> Result<(Msg, Option<OwnedFd>), u32> {
        let query = std::str::from_utf8(query).ok().filter(|q| !q.trim().is_empty()).ok_or(ERR_BAD_REQUEST)?;
        let page = self.page(index)?;
        let (_, height) = page.size();
        // Poppler looks for the codes that an old Nepali font stores, not for what the page shows, and it reads spaces into
        // the words of these scripts.
        if let Some((letters, old)) = letters(&page, &mut self.old.borrow_mut())
            && (old || query.chars().any(indic))
        {
            let mut rects = Vec::new();
            for [x0, y0, x1, y1] in letters.find(query).into_iter().take(MAX_RECTS) {
                push_rect(&mut rects, x0, y0, x1, y1);
            }
            let count = u32::try_from(rects.len() / 16).unwrap_or(0);
            let fd = if count > 0 { Some(sealed("preview-find", &rects)?) } else { None };
            return Ok((Msg::new(OP_FIND_REPLY, index, count, 0, 0), fd));
        }
        let hits = page.find_text_with_options(
            query,
            poppler::FindFlags::DEFAULT | poppler::FindFlags::IGNORE_DIACRITICS | poppler::FindFlags::MULTILINE,
        );
        let mut rects = Vec::new();
        // poppler reports hits with the origin at the bottom left of the page.
        for hit in hits.iter().take(MAX_RECTS) {
            push_rect(&mut rects, hit.x1(), height - hit.y2(), hit.x2(), height - hit.y1());
        }
        let count = u32::try_from(rects.len() / 16).unwrap_or(0);
        let fd = if count > 0 { Some(sealed("preview-find", &rects)?) } else { None };
        Ok((Msg::new(OP_FIND_REPLY, index, count, 0, 0), fd))
    }

    /// The text inside `area` (4 f32 in points, top left origin) on page `index`, and the rects that cover it.
    ///
    /// # Errors
    /// `ERR_RANGE` for a page past the end, `ERR_BAD_REQUEST` for a bad area or unit.
    pub fn select(&self, index: u32, unit: u32, area: &[u8]) -> Result<(Msg, Option<OwnedFd>), u32> {
        let unit = match unit {
            SELECT_GLYPH => Unit::Letter,
            SELECT_WORD => Unit::Word,
            SELECT_LINE => Unit::Line,
            _ => return Err(ERR_BAD_REQUEST),
        };
        let v: Vec<f64> = area
            .as_chunks::<4>()
            .0
            .iter()
            .map(|c| f64::from(f32::from_le_bytes(*c)))
            .collect();
        if area.len() != 16 || v.iter().any(|x| !x.is_finite()) {
            return Err(ERR_BAD_REQUEST);
        }
        let page = self.page(index)?;
        // A drag asks for the same page at every step.
        let mut held = self.letters.borrow_mut();
        if held.as_ref().is_none_or(|(at, _)| *at != index) {
            *held = Some((index, letters(&page, &mut self.old.borrow_mut()).map(|(letters, _)| letters)));
        }
        let (text, mut lines) = match held.as_ref() {
            Some((_, Some(page))) => {
                let taken = page.between((v[0], v[1]), (v[2], v[3]), unit);
                (page.text(taken.clone()), page.areas(taken))
            }
            _ => (String::new(), Vec::new()),
        };
        lines.truncate(MAX_RECTS);
        let count = lines.len();
        let mut out = Vec::new();
        for [x0, y0, x1, y1] in lines {
            push_rect(&mut out, x0, y0, x1, y1);
        }
        out.extend_from_slice(text.as_bytes());
        let len = u32::try_from(text.len()).map_err(|_| ERR_TOO_LARGE)?;
        // An empty selection has no fd: the window cannot map an empty file.
        let fd = if out.is_empty() { None } else { Some(sealed("preview-select", &out)?) };
        Ok((Msg::new(OP_SELECT_REPLY, len, u32::try_from(count).unwrap_or(0), 0, 0), fd))
    }

    /// # Errors
    /// A numeric reason for a locked, invalid or unreadable PDF.
    pub fn open(file: File) -> Result<Self, u32> {
        Self::open_with_password(file, &[]).map_err(|(code, _)| code)
    }

    pub(crate) fn open_with_password(file: File, bytes: &[u8]) -> Result<Self, (u32, String)> {
        use crate::proto::{ERR_DAMAGED, ERR_ENCRYPTION, ERR_NOT_PDF, ERR_PASSWORD};
        use std::os::fd::IntoRawFd;
        let password = match bytes {
            [] => None,
            _ if bytes.contains(&0) => return Err((ERR_BAD_REQUEST, String::new())),
            _ => Some(std::str::from_utf8(bytes).map_err(|_| (ERR_BAD_REQUEST, String::new()))?),
        };
        let kept = file.try_clone().map_err(|_| (ERR_DECODE, String::new()))?;
        let doc = poppler::Document::from_fd(file.into_raw_fd(), password).map_err(|err| {
            let detail = err.message();
            let lower = detail.to_ascii_lowercase();
            let code = if lower.contains("unsupported") && (lower.contains("encrypt") || lower.contains("security handler")) {
                ERR_ENCRYPTION
            } else if err.matches(poppler::Error::Encrypted)
                || (password.is_some() && (err.matches(poppler::Error::Damaged) || err.matches(poppler::Error::BadCatalog)))
            {
                // Ubuntu's Poppler can report Damaged for a wrong password on a previously locked file.
                ERR_PASSWORD
            } else if err.matches(poppler::Error::Invalid) {
                ERR_NOT_PDF
            } else if err.matches(poppler::Error::Damaged) || err.matches(poppler::Error::BadCatalog) {
                ERR_DAMAGED
            } else {
                ERR_DECODE
            };
            let safe = if password.is_some() || code == ERR_PASSWORD {
                String::new()
            } else {
                detail.chars().filter(|c| !c.is_control()).take(crate::proto::MAX_PAYLOAD / 4).collect()
            };
            (code, safe)
        })?;
        Ok(Self { doc, file: kept, password: bytes.to_vec(), engine: None, known: Vec::new(), picked: Vec::new(), seals: Vec::new(), scans: crate::scans::Scans::default(), look: None, open: None, paper: Paper::White, photos: HashMap::new(), letters: RefCell::default(), old: RefCell::default() })
    }

    #[must_use]
    pub fn info(&self) -> Msg {
        let pages = u32::try_from(self.doc.n_pages()).unwrap_or(0);
        let (w, h) = self.doc.page(0).map_or((0.0, 0.0), |p| p.size());
        Msg::new(OP_INFO_REPLY, KIND_PDF, pages, centi_points(w), centi_points(h))
    }

    /// The sizes of the pages from `first` on, at most `MAX_SIZES` of them.
    ///
    /// # Errors
    /// `ERR_RANGE` for a page index past the end, `ERR_DECODE` when the reply cannot be written.
    pub fn sizes(&self, first: u32) -> Result<(Msg, OwnedFd), u32> {
        let pages = u32::try_from(self.doc.n_pages()).unwrap_or(0);
        if first >= pages {
            return Err(ERR_RANGE);
        }
        let end = pages.min(first.saturating_add(MAX_SIZES));
        let mut bytes = Vec::with_capacity((end - first) as usize * 8);
        for index in first..end {
            let (w, h) = self.page(index).map_or((0.0, 0.0), |p| p.size());
            bytes.extend_from_slice(&(w as f32).to_le_bytes());
            bytes.extend_from_slice(&(h as f32).to_le_bytes());
        }
        Ok((Msg::new(OP_SIZES_REPLY, first, end - first, 0, 0), sealed("preview-sizes", &bytes)?))
    }

    /// Renders one page `width` pixels wide on its paper, at most `max_height` pixels high. `page`: its index and turn.
    ///
    /// # Errors
    /// `ERR_RANGE` for a page index past the end, `ERR_TOO_LARGE` for a size over the caps.
    pub fn render(&mut self, page: u32, width: u32, max_height: u32) -> Result<(Msg, OwnedFd), u32> {
        let (index, turn) = Turn::split(page);
        let page = self.page(index)?;
        let (pw, ph) = turn.size(page.size());
        if width == 0 || width > MAX_WIDTH || pw <= 0.0 || ph <= 0.0 {
            return Err(ERR_TOO_LARGE);
        }
        let scale = f64::from(width) / pw;
        #[allow(clippy::cast_possible_truncation, clippy::cast_sign_loss)]
        let height = (ph * scale).ceil().max(1.0) as u32;
        if height > MAX_HEIGHT.min(max_height.max(1)) {
            return Err(ERR_TOO_LARGE);
        }
        self.draw(&page, (index, turn), scale, 0, 0, width, height)
    }

    /// Renders the `w` x `h` pixel part at (`x`, `y`) of the page drawn `page_width` pixels wide, on its paper. `page`:
    /// its index and turn.
    ///
    /// # Errors
    /// `ERR_RANGE` for a page index past the end, `ERR_TOO_LARGE` for a tile or scale over the caps.
    pub fn render_tile(&mut self, page: u32, page_width: u32, x: u32, y: u32, w: u32, h: u32) -> Result<(Msg, OwnedFd), u32> {
        let (index, turn) = Turn::split(page);
        let page = self.page(index)?;
        let (pw, ph) = turn.size(page.size());
        if page_width == 0 || page_width > MAX_TILE_SCALE_WIDTH || pw <= 0.0 || ph <= 0.0 {
            return Err(ERR_TOO_LARGE);
        }
        if w == 0 || h == 0 || w > MAX_TILE || h > MAX_TILE {
            return Err(ERR_TOO_LARGE);
        }
        let scale = f64::from(page_width) / pw;
        if f64::from(x) >= f64::from(page_width) || f64::from(y) >= ph * scale {
            return Err(ERR_RANGE);
        }
        self.draw(&page, (index, turn), scale, x, y, w, h)
    }

    /// The first page fitted in a `size` x `size` box on white, as PNG (the freedesktop thumbnailer contract).
    ///
    /// # Errors
    /// `ERR_RANGE` without pages, `ERR_TOO_LARGE` for a size over `MAX_THUMBNAIL`, `ERR_DECODE` when writing fails.
    pub fn thumbnail_png(&self, size: u32, out: &mut impl std::io::Write) -> Result<(), u32> {
        let page = self.page(0)?;
        let (pw, ph) = page.size();
        if size == 0 || size > MAX_THUMBNAIL || pw <= 0.0 || ph <= 0.0 {
            return Err(ERR_TOO_LARGE);
        }
        let scale = f64::from(size) / pw.max(ph);
        #[allow(clippy::cast_possible_truncation)]
        let (w, h) = (((pw * scale).round() as i32).max(1), ((ph * scale).round() as i32).max(1));
        let surface = cairo::ImageSurface::create(cairo::Format::Rgb24, w, h).map_err(|_| ERR_DECODE)?;
        {
            let cr = cairo::Context::new(&surface).map_err(|_| ERR_DECODE)?;
            cr.set_source_rgb(1.0, 1.0, 1.0);
            cr.paint().map_err(|_| ERR_DECODE)?;
            cr.scale(scale, scale);
            page.render(&cr);
        }
        surface.write_to_png(out).map_err(|_| ERR_DECODE)
    }
}

#[cfg(test)]
mod tests {
    use super::whole_words;

    #[test]
    fn narrow_spaces_inside_words_go() {
        // As poppler gives a line of 9 pt: the letters end to end, the spaces with the gap they stand for.
        let read = |line: &[(&str, f64)]| {
            let (mut codes, mut boxes, mut x) = (Vec::new(), Vec::new(), 50.0);
            for (text, space) in line {
                for c in text.chars() {
                    boxes.push([x, 100.0, x + 6.0, 118.7]);
                    codes.push(c);
                    x += 6.0;
                }
                boxes.push([x, 100.0, x + space, 118.7]);
                codes.push(' ');
                x += space;
            }
            whole_words(codes, boxes).0.into_iter().collect::<String>()
        };
        assert_eq!(read(&[("भाडा", 2.5), ("हरे", 1.0), ("क", 2.6), ("कु", 0.5), ("रा", 2.6), ("क्", 0.5), ("ता", 3.0)]).trim_end(), "भाडा हरेक कुरा क्ता");
        // Nothing changes in other scripts, nor beside them.
        assert_eq!(read(&[("re", 1.0), ("ad", 3.0), ("के", 1.0), ("ok", 3.0)]).trim_end(), "re ad के ok");
    }
}
