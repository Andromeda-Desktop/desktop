//! Pages that are scans: each is made anew (`andromeda_pdf::scan`) and waits with the words read from it until all go in
//! as one change. Making one takes most of a second, so the window has it done by further helpers of the same document.

use crate::decode::{Pdf, paint, sealed};
use crate::edit::{Reader, read_large};
use crate::proto::{ERR_BAD_REQUEST, ERR_DECODE, ERR_RANGE, Msg, OP_SAVED, OP_SCAN_MADE, OP_SCAN_PIXELS_REPLY};
use crate::turn::Turn;
use andromeda_pdf::doc::{Doc, Page};
use andromeda_pdf::object::{Id, Parser, Token};
use andromeda_pdf::scan::{self, Photo, Sheet, Way};
use andromeda_pdf::scanned::{self, Held, New, Word};
use andromeda_pdf::{letters, placed};
use rustix::fd::OwnedFd;

type Reply = Result<(Msg, Option<OwnedFd>), u32>;

pub const CUT: u32 = 1;
pub const STRAIGHTENED: u32 = 2;
pub const TURNED: u32 = 4;
pub const LIT: u32 = 8;
pub const NO_SCAN: u32 = 16;
/// The page had words already: they came along, so nobody needs to read it.
pub const WORDS: u32 = 32;

/// Pixels of a new page along its longer side: 360 to an inch of A4.
const LONGEST: usize = 4200;
/// Words that are kept of a page, and the bytes of one.
const MOST_WORDS: usize = 20_000;
const LONGEST_WORD: usize = 1024;

#[derive(Default)]
pub struct Scans {
    /// The page last made: its pixels.
    last: Option<Sheet>,
    waiting: Vec<(Id, New)>,
    /// Which pictures show on which page, and how many changes the document held then.
    places: Option<(usize, Vec<(Id, placed::Place)>)>,
}

/// Nothing is on the page but pictures: no line, no area, no letter.
fn only_pictures(doc: &Doc, page: &Page) -> bool {
    let object = doc.get(page.id);
    let Some(dict) = object.dict() else { return false };
    let contents = placed::contents(doc, dict);
    let mut parser = Parser::new(&contents);
    let mut shown = 0;
    while let Some(token) = parser.token() {
        if let Token::Op(op) = token {
            match op.as_slice() {
                b"Do" => shown += 1,
                b"q" | b"Q" | b"cm" | b"gs" => {}
                _ => return false,
            }
        }
    }
    shown > 0
}

/// The words of a page that nobody sees, from an earlier reading: corners in points from the top left of the page as it
/// shows. Empty when some of them say nothing.
fn read_before(doc: &Doc, page: &Page) -> Vec<Word> {
    let all = letters::letters(doc, page);
    let mut out: Vec<Word> = Vec::new();
    // Where the last letter ended, and its size; none after a gap.
    let mut end: Option<(f64, f64, f64)> = None;
    for letter in &all.all {
        let said = all.says(letter);
        if said.contains('\u{fffd}') {
            return Vec::new();
        }
        let long = letter.dx.hypot(letter.dy);
        if said.trim().is_empty() || said.contains('\0') || long < 1e-3 || letter.size <= 0.0 {
            end = None;
            continue;
        }
        let (cos, sin) = (letter.dx / long, letter.dy / long);
        // The foot of a word is a fifth of its height below its line, as `scanned` puts it.
        let at = |along: f64, up: f64| (letter.x + cos * along + sin * up * letter.size, letter.y + sin * along - cos * up * letter.size);
        let near = end.is_some_and(|(x, y, size)| (x - letter.x).hypot(y - letter.y) < size * 0.25 && (size - letter.size).abs() < size * 0.1);
        if let (true, Some(word)) = (near && out.last().is_some_and(|w| w.text.len() < LONGEST_WORD / 2), out.last_mut()) {
            word.text.push_str(said);
            word.at[1] = at(long, 0.8);
            word.at[2] = at(long, -0.2);
        } else if out.len() < MOST_WORDS {
            out.push(Word { text: said.trim_start().to_owned(), at: [at(0.0, 0.8), at(long, 0.8), at(long, -0.2), at(0.0, -0.2)] });
        }
        end = (!said.ends_with(char::is_whitespace)).then_some((letter.x + letter.dx, letter.y + letter.dy, letter.size));
    }
    for word in &mut out {
        // They stand from left to right on the page.
        if word.text.chars().any(scanned::leftward) {
            word.text = word.text.chars().rev().collect();
        }
    }
    out
}

/// Red, green and blue of cairo's pixels.
fn plain(mut surface: cairo::ImageSurface) -> Result<Vec<u8>, u32> {
    let (w, h) = (usize::try_from(surface.width()).map_err(|_| ERR_DECODE)?, usize::try_from(surface.height()).map_err(|_| ERR_DECODE)?);
    let stride = usize::try_from(surface.stride()).map_err(|_| ERR_DECODE)?;
    let data = surface.data().map_err(|_| ERR_DECODE)?;
    let mut out = Vec::with_capacity(w * h * 3);
    for row in data.chunks(stride).take(h) {
        out.extend(row[..w * 4].as_chunks::<4>().0.iter().flat_map(|p| [p[2], p[1], p[0]]));
    }
    Ok(out)
}

impl Pdf {
    /// The part of a page that is a scan, x0, y0, x1, y1 as it shows, and the pixels to a point in it.
    fn scan_on(&mut self, index: u32) -> Result<Option<([f64; 4], f64)>, u32> {
        let mut places = self.scans.places.take();
        let doc = self.engine()?;
        let edits = doc.edits();
        if places.as_ref().is_none_or(|p| p.0 != edits) {
            places = Some((edits, placed::places(doc).into_iter().collect()));
        }
        let page = *doc.pages().get(index as usize).ok_or(ERR_RANGE)?;
        let (w, h) = page.size();
        let mut area: Option<[f64; 4]> = None;
        let mut dense: f64 = 0.0;
        for (id, place) in places.iter().flat_map(|p| &p.1).filter(|(_, place)| place.page == index) {
            let object = doc.get(*id);
            let Some(pixels) = object.dict().and_then(|d| Some((doc.at(d, "Width").number()?, doc.at(d, "Height").number()?))) else { continue };
            let shown = page.rect_to_shown(place.area);
            let part = [shown[0].max(0.0), shown[1].max(0.0), shown[2].min(w), shown[3].min(h)];
            if place.size.0 < 1.0 || place.size.1 < 1.0 || part[2] <= part[0] || part[3] <= part[1] {
                continue;
            }
            dense = dense.max((pixels.0 / place.size.0).max(pixels.1 / place.size.1));
            area = Some(area.map_or(part, |a| [a[0].min(part[0]), a[1].min(part[1]), a[2].max(part[2]), a[3].max(part[3])]));
        }
        let marked = doc.get(page.id).dict().is_some_and(|d| doc.at(d, "Annots").array().is_some_and(|a| !a.is_empty()));
        // Words that nobody sees are from an earlier reading; seen ones say that this is no scan.
        let silent = letters::letters(doc, &page).all.iter().all(|l| l.hidden);
        let bare = only_pictures(doc, &page);
        self.scans.places = places;
        let Some(area) = area.filter(|_| silent && !marked) else { return Ok(None) };
        if bare {
            return Ok(Some((area, dense)));
        }
        let share = (area[2] - area[0]) * (area[3] - area[1]) / (w * h);
        Ok((share > 0.6).then_some(([0.0, 0.0, w, h], dense)))
    }

    /// # Errors
    /// `ERR_DECODE` when the engine cannot open the document.
    pub fn scan_any(&mut self) -> Result<Msg, u32> {
        const FIRST: u32 = 64;
        let count = u32::try_from(self.engine()?.pages().len()).unwrap_or(0).min(FIRST);
        let mut some = 0;
        for index in 0..count {
            some += u32::from(self.scan_on(index)?.is_some());
        }
        Ok(Msg::new(OP_SAVED, some, 0, 0, 0))
    }

    /// # Errors
    /// `ERR_RANGE` for a page past the end.
    #[allow(clippy::cast_possible_truncation, clippy::cast_sign_loss)]
    pub fn scan_make(&mut self, index: u32) -> Reply {
        self.scans.last = None;
        let Some((area, dense)) = self.scan_on(index)? else { return Ok((Msg::new(OP_SCAN_MADE, index, NO_SCAN, 0, 0), None)) };
        let (w, h) = (area[2] - area[0], area[3] - area[1]);
        let scale = dense.min(LONGEST as f64 * 1.5 / w.max(h));
        let size = ((w * scale).round().max(1.0), (h * scale).round().max(1.0));
        let page = self.page(index)?;
        let surface = paint(&page, Turn::default(), scale, (area[0] * scale).round() as u32, (area[1] * scale).round() as u32, size.0 as u32, size.1 as u32)?;
        let (across, down) = (size.0 as usize, size.1 as usize);
        let rgb = plain(surface)?;
        let photo = Photo { width: across, height: down, rgb: &rgb };
        let look = scan::look(&photo);
        let words = {
            let doc = self.engine()?;
            let page = *doc.pages().get(index as usize).ok_or(ERR_RANGE)?;
            read_before(doc, &page)
        };
        let mut done = if words.is_empty() { 0 } else { WORDS };
        let (sheet, held, points) = if look.nothing() {
            let gray = rgb.as_chunks::<3>().0.iter().map(|p| ((u32::from(p[0]) * 77 + u32::from(p[1]) * 150 + u32::from(p[2]) * 29) >> 8) as u8).collect();
            (Sheet { width: across, height: down, pixels: gray, gray: true }, None, (w, h))
        } else {
            for (flag, set) in [(CUT, look.sheet.is_some()), (STRAIGHTENED, look.lean != 0.0), (TURNED, look.turns != 0), (LIT, look.paper)] {
                done |= if set { flag } else { 0 };
            }
            let sheet = scan::make(&photo, &look, LONGEST);
            // As large as it was; a sheet that was cut out fits where the photo was.
            let (sw, sh) = (sheet.width as f64, sheet.height as f64);
            let points = if look.sheet.is_some() {
                let (short, long) = (w.min(h), w.max(h));
                let fit = if sw > sh { (long / sw).min(short / sh) } else { (short / sw).min(long / sh) };
                (sw * fit, sh * fit)
            } else if look.turns % 2 == 1 {
                (h, w)
            } else {
                (w, h)
            };
            let held = scanned::held(&sheet).ok_or(ERR_DECODE)?;
            (sheet, Some(held), points)
        };
        let mut body = Vec::new();
        for v in [points.0, points.1, area[0], area[1], 0.0, 0.0] {
            body.extend_from_slice(&(v as f32).to_le_bytes());
        }
        let (kind, data) = held.as_ref().map_or((0, &[][..]), Held::tell);
        for v in [sheet.width as u32, sheet.height as u32, kind, u32::try_from(data.len()).map_err(|_| ERR_DECODE)?] {
            body.extend_from_slice(&v.to_le_bytes());
        }
        body.extend_from_slice(data);
        if !words.is_empty() {
            let way = Way::new((across, down), &look, LONGEST);
            body.extend_from_slice(&u32::try_from(words.len()).map_err(|_| ERR_DECODE)?.to_le_bytes());
            for word in &words {
                for (x, y) in word.at {
                    let on = way.onto((x - area[0]) * scale, (y - area[1]) * scale);
                    body.extend_from_slice(&(on.0 as f32).to_le_bytes());
                    body.extend_from_slice(&(on.1 as f32).to_le_bytes());
                }
                body.extend_from_slice(&u32::try_from(word.text.len()).map_err(|_| ERR_DECODE)?.to_le_bytes());
                body.extend_from_slice(word.text.as_bytes());
            }
        }
        let msg = Msg::new(OP_SCAN_MADE, index, done, sheet.width as u32, sheet.height as u32);
        self.scans.last = Some(sheet);
        Ok((msg, Some(sealed("preview-scan", &body)?)))
    }

    /// # Errors
    /// `ERR_RANGE` when no page was made.
    pub fn scan_pixels(&mut self) -> Result<(Msg, OwnedFd), u32> {
        let sheet = self.scans.last.take().ok_or(ERR_RANGE)?;
        let side = |v: usize| u32::try_from(v).map_err(|_| ERR_DECODE);
        let channels = if sheet.gray { 1 } else { 3 };
        Ok((Msg::new(OP_SCAN_PIXELS_REPLY, side(sheet.width)?, side(sheet.height)?, side(sheet.width * channels)?, side(channels)?), sealed("preview-scan", &sheet.pixels)?))
    }

    /// # Errors
    /// `ERR_RANGE` for a page past the end, `ERR_BAD_REQUEST` for a malformed body.
    pub fn scan_keep(&mut self, index: u32, fd: Option<OwnedFd>) -> Result<Msg, u32> {
        let body = read_large(fd)?;
        let mut r = Reader { bytes: &body };
        let size = (r.f64()?, r.f64()?);
        let corner = (r.f64()?, r.f64()?);
        let _ = (r.f64()?, r.f64()?);
        let (across, down, kind, long) = (r.u32()?, r.u32()?, r.u32()?, r.u32()? as usize);
        if !(1.0..=14_400.0).contains(&size.0) || !(1.0..=14_400.0).contains(&size.1) || across == 0 || down == 0 {
            return Err(ERR_BAD_REQUEST);
        }
        let data = r.take(long)?.to_vec();
        let picture = if kind == 0 { None } else { Some(Held::told(kind, across, down, data).ok_or(ERR_BAD_REQUEST)?) };
        let count = r.u32()? as usize;
        if count > MOST_WORDS {
            return Err(ERR_BAD_REQUEST);
        }
        let mut words = Vec::with_capacity(count);
        for _ in 0..count {
            let mut at = [(0.0, 0.0); 4];
            for p in &mut at {
                *p = (r.f64()?, r.f64()?);
            }
            let long = r.u32()? as usize;
            if long > LONGEST_WORD {
                return Err(ERR_BAD_REQUEST);
            }
            words.push(Word { text: std::str::from_utf8(r.take(long)?).map_err(|_| ERR_BAD_REQUEST)?.to_owned(), at });
        }
        let id = self.engine()?.pages().get(index as usize).ok_or(ERR_RANGE)?.id;
        self.scans.waiting.retain(|(other, _)| *other != id);
        if picture.is_some() || !words.is_empty() {
            self.scans.waiting.push((id, New { picture, size, corner, pixels: (across as usize, down as usize), words }));
        }
        Ok(Msg::new(OP_SAVED, 0, 0, 0, 0))
    }

    /// # Errors
    /// `ERR_DECODE` when the document no longer opens.
    pub fn scan_go(&mut self, none: bool) -> Reply {
        let waiting = std::mem::take(&mut self.scans.waiting);
        let count = u32::try_from(waiting.len()).unwrap_or(0);
        let doc = self.engine()?;
        if none || !scanned::renew(doc, waiting) {
            return self.edited(&[], 0);
        }
        let touched = doc.touched();
        self.edited(&touched, count)
    }
}
