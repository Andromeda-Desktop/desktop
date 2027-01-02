//! A Word file, opened and laid out by our own engine (`andromeda-office`). It answers what a PDF does when the window
//! shows it: its pages, their text, links and headings.

use crate::decode::{MAX_HEIGHT, MAX_RECTS, MAX_THUMBNAIL, MAX_TILE, MAX_TILE_SCALE_WIDTH, MAX_WIDTH, centi_points, pixels, push_rect, sealed};
use crate::paper::Paper;
use crate::proto::{
    ERR_BAD_REQUEST, ERR_DAMAGED, ERR_DECODE, ERR_NOT_PDF, ERR_PASSWORD, ERR_RANGE, ERR_TOO_LARGE, KIND_WORD, LINK_PAGE, LINK_URI, MAX_SIZES,
    Msg, OP_FIND, OP_FIND_REPLY, OP_INFO, OP_INFO_REPLY, OP_LINKS, OP_LINKS_REPLY, OP_OUTLINE, OP_OUTLINE_REPLY, OP_PAGE, OP_RENDER,
    OP_RENDER_TILE, OP_SELECT, OP_SELECT_REPLY, OP_SIZES, OP_SIZES_REPLY, OP_EDIT_REPLY, OP_PEN, OP_PEN_CHANGE, OP_PEN_REPLY, OP_REDO, OP_SAVE, OP_SAVED, OP_UNDO,
    PEN_BY, PEN_CASE, PEN_COUNT, PEN_ENTER, PEN_KEY, PEN_LOOK, PEN_PRESS, PEN_REPLACE, PEN_RUB, PEN_SEEK, PEN_STYLES, PEN_TEXT, PEN_WHERE, PEN_WRITE,
    SEEK_BACK, SEEK_CASE, SEEK_WHOLE, SELECT_GLYPH, SELECT_LINE, SELECT_WORD,
};
use crate::select::{Letters, Unit};
use crate::turn::Turn;
use andromeda_word::pen::{Key, Look, Press, Rub};
use andromeda_word::words::{Case, Like};
use andromeda_word::{Error, Goes, Word};
use rustix::fd::OwnedFd;
use std::collections::HashMap;
use std::fs::File;
use std::io::{Read, Write};

/// A larger file is no document that somebody wrote.
const MAX_FILE: u64 = 512 << 20;
/// The most text that goes in at once.
const MAX_TYPED: u64 = 64 << 20;

pub type Reply = Result<(Msg, Option<OwnedFd>), u32>;

pub struct WordFile {
    word: Word,
    paper: Paper,
    photos: HashMap<u32, Vec<[f64; 4]>>,
    /// Of the page that was last asked for: a drag asks at every step.
    letters: Option<(u32, Option<Letters>)>,
}

/// Reads the list of fonts. Before the sandbox, which hides folders.
pub fn load_fonts() {
    andromeda_word::load_fonts();
}

/// A look as the window writes it: a letter for what it is, then its value.
fn look(said: &str) -> Option<Look> {
    let (what, value) = said.split_at_checked(1)?;
    let yes = value == "1";
    let small = || value.parse::<u8>().ok();
    let points = || value.parse::<f32>().ok().filter(|v| v.is_finite());
    let color = || match value {
        "-" => Some(None),
        _ => u32::from_str_radix(value, 16).ok().map(|c| c.to_be_bytes()).map(|[_, r, g, b]| Some([r, g, b])),
    };
    Some(match what {
        "b" => Look::Bold(yes),
        "i" => Look::Italic(yes),
        "u" => Look::Underline(yes),
        "s" => Look::Strike(yes),
        "r" => Look::Raised(small()?),
        "z" => Look::Size(points()?),
        "f" => Look::Font(value.to_owned()),
        "c" => Look::Color(color()?),
        "h" => Look::Highlight(color()?),
        "a" => Look::Align(small()?),
        "l" => Look::Lines(points()?),
        "n" => Look::Indent(value.parse().ok()?),
        "y" => Look::Style(value.to_owned()),
        "x" => Look::Plain,
        _ => return None,
    })
}

fn like(flags: u32) -> Like {
    Like { case: flags & SEEK_CASE != 0, whole: flags & SEEK_WHOLE != 0 }
}

fn said(text: &str) -> Reply {
    let fd = if text.is_empty() { None } else { Some(sealed("preview-select", text.as_bytes())?) };
    Ok((Msg::new(OP_SELECT_REPLY, number(text.len()), 0, 0, 0), fd))
}

fn number(value: usize) -> u32 {
    u32::try_from(value).unwrap_or(u32::MAX)
}

impl WordFile {
    /// # Errors
    /// `ERR_PASSWORD` for a locked file, `ERR_NOT_PDF` for one that is no Word file, `ERR_DAMAGED` for a broken one.
    pub fn open(file: File, password: &[u8]) -> Result<Self, u32> {
        let password = match password {
            [] => None,
            _ => Some(std::str::from_utf8(password).map_err(|_| ERR_BAD_REQUEST)?),
        };
        let mut bytes = Vec::new();
        file.take(MAX_FILE + 1).read_to_end(&mut bytes).map_err(|_| ERR_DECODE)?;
        if bytes.len() as u64 > MAX_FILE {
            return Err(ERR_TOO_LARGE);
        }
        let word = Word::open(&bytes, password).map_err(|e| match e {
            Error::Password => ERR_PASSWORD,
            Error::NotWord => ERR_NOT_PDF,
            Error::Damaged => ERR_DAMAGED,
        })?;
        Ok(Self { word, paper: Paper::White, photos: HashMap::new(), letters: None })
    }

    pub fn set_paper(&mut self, paper: Paper) {
        self.paper = paper;
    }

    /// Answers a request.
    ///
    /// # Errors
    /// `ERR_*`.
    pub fn answer(&mut self, req: &Msg, payload: &[u8]) -> Reply {
        match req.op {
            OP_INFO => Ok((self.info(), None)),
            OP_SIZES => self.sizes(req.a),
            OP_RENDER => self.render(req.a, req.b, req.c),
            OP_RENDER_TILE => self.render_tile(req.a, req.b, [req.c, req.d, req.e >> 16, req.e & 0xFFFF]),
            OP_FIND => self.find(req.a, payload),
            OP_SELECT => self.select(req.a, req.b, payload),
            OP_LINKS => self.links(req.a),
            OP_OUTLINE => self.outline(),
            OP_PEN => self.pen(req, payload),
            _ => Err(ERR_BAD_REQUEST),
        }
    }

    /// Answers a request that comes with something to read or a place to write to.
    ///
    /// # Errors
    /// `ERR_*`.
    pub fn change(&mut self, req: &Msg, fd: Option<OwnedFd>) -> Reply {
        match req.op {
            OP_SAVE => {
                let bytes = self.word.save().map_err(|_| ERR_DECODE)?;
                File::from(fd.ok_or(ERR_BAD_REQUEST)?).write_all(&bytes).map_err(|_| ERR_DECODE)?;
                Ok((Msg::new(OP_SAVED, 0, 0, 0, 0), None))
            }
            OP_UNDO | OP_REDO => {
                let before = self.word.count();
                if self.word.turn_back(req.op == OP_REDO) { self.changed(before) } else { Err(ERR_RANGE) }
            }
            OP_PEN_CHANGE => self.write(req, fd),
            _ => Err(ERR_BAD_REQUEST),
        }
    }

    fn write(&mut self, req: &Msg, fd: Option<OwnedFd>) -> Reply {
        let mut body = String::new();
        let file = File::from(fd.ok_or(ERR_BAD_REQUEST)?);
        file.take(MAX_TYPED + 1).read_to_string(&mut body).map_err(|_| ERR_BAD_REQUEST)?;
        if body.len() as u64 > MAX_TYPED {
            return Err(ERR_TOO_LARGE);
        }
        let mut parts = body.splitn(3, '\n');
        let (place, looks, text) = (parts.next().unwrap_or(""), parts.next().unwrap_or(""), parts.next().unwrap_or(""));
        if !place.is_empty() && !self.word.go(place) {
            return Err(ERR_RANGE);
        }
        let looks = looks.split('\t').filter(|l| !l.is_empty()).map(|l| look(l).ok_or(ERR_BAD_REQUEST)).collect::<Result<Vec<_>, _>>()?;
        if req.c == 1 {
            self.word.new_step();
        }
        let before = self.word.count();
        let mut times = 0;
        let done = match req.a {
            PEN_WRITE => {
                for look in &looks {
                    self.word.next_look(look.clone());
                }
                self.word.write(text)
            }
            PEN_ENTER => self.word.enter(),
            PEN_RUB => self.word.rub(*[Rub::Back, Rub::Forward, Rub::WordBack, Rub::WordForward].get(req.b as usize).ok_or(ERR_BAD_REQUEST)?),
            PEN_LOOK => self.word.dress(&looks),
            PEN_REPLACE => {
                let (what, with) = text.split_once(PEN_BY).ok_or(ERR_BAD_REQUEST)?;
                times = self.word.replace_all(what, with, like(req.b));
                times > 0
            }
            PEN_CASE => self.word.recase(*[Case::Upper, Case::Lower, Case::Words, Case::Sentence].get(req.b as usize).ok_or(ERR_BAD_REQUEST)?),
            _ => return Err(ERR_BAD_REQUEST),
        };
        if !done {
            return Err(ERR_RANGE);
        }
        let (mut reply, fd) = self.changed(before)?;
        reply.b = number(times);
        Ok((reply, fd))
    }

    /// The document is another one now: which pages to draw again.
    fn changed(&mut self, before: usize) -> Reply {
        self.letters = None;
        self.photos.clear();
        let (count, first) = (self.word.count(), self.word.touched());
        let mut out: Vec<u32> = (first..count).map(number).collect();
        let pages = number(out.len());
        let moved = if before == count { 0 } else { number(count) };
        if moved > 0 {
            out.extend((0..count).map(|page| if page < before { number(page) } else { u32::MAX }));
        }
        let bytes: Vec<u8> = out.into_iter().flat_map(u32::to_le_bytes).collect();
        let fd = if bytes.is_empty() { None } else { Some(sealed("preview-edit", &bytes)?) };
        Ok((Msg::new(OP_EDIT_REPLY, pages, 0, number(self.word.changes()), moved), fd))
    }

    fn pen(&mut self, req: &Msg, payload: &[u8]) -> Reply {
        match req.a {
            PEN_WHERE => {}
            PEN_PRESS => {
                let press = *[Press::Caret, Press::Extend, Press::Word, Press::Paragraph].get(req.b as usize).ok_or(ERR_BAD_REQUEST)?;
                let at: Vec<f64> = payload.as_chunks::<4>().0.iter().map(|c| f64::from(f32::from_le_bytes(*c))).collect();
                let [x, y] = at[..] else { return Err(ERR_BAD_REQUEST) };
                if !x.is_finite() || !y.is_finite() {
                    return Err(ERR_BAD_REQUEST);
                }
                self.word.press(req.c as usize, x, y, press);
            }
            PEN_KEY => {
                self.word.key(*Key::ALL.get(req.b as usize).ok_or(ERR_BAD_REQUEST)?, req.c == 1);
            }
            PEN_TEXT => return said(&self.word.selected()),
            PEN_STYLES => return said(&self.styles()),
            PEN_COUNT => {
                let (words, letters) = self.word.count_words();
                return said(&format!("{words} {letters}"));
            }
            PEN_SEEK => {
                let what = std::str::from_utf8(payload).ok().filter(|w| !w.is_empty()).ok_or(ERR_BAD_REQUEST)?;
                let (all, at) = self.word.seek(what, like(req.b), req.b & SEEK_BACK != 0).unwrap_or_default();
                let (mut reply, fd) = self.where_now()?;
                (reply.d, reply.e) = (number(all), number(at));
                return Ok((reply, fd));
            }
            _ => return Err(ERR_BAD_REQUEST),
        }
        self.where_now()
    }

    /// The styles, as the window reads them. A name with a tab or a line break in it would read as more than one.
    fn styles(&self) -> String {
        let plain = |text: &str| text.replace(char::is_control, " ");
        let line = |s: &andromeda_word::words::Shown| {
            let bits = u32::from(s.bold) | u32::from(s.italic) << 1 | u32::from(s.underline) << 2;
            let color = s.color.map_or_else(String::new, |[r, g, b]| format!("{r:02x}{g:02x}{b:02x}"));
            format!("{}\t{}\t{}\t{}\t{bits}\t{color}\n", plain(&s.id), plain(&s.name), plain(&s.font), s.size)
        };
        self.word.styles().iter().map(line).collect()
    }

    #[allow(clippy::cast_possible_truncation)]
    fn where_now(&self) -> Reply {
        let word = &self.word;
        let mut out = Vec::new();
        let (page, [x, top, height]) = word.caret().map_or((u32::MAX, [0.0; 3]), |(page, at)| (number(page), at));
        out.extend(page.to_le_bytes());
        for v in [x, top, height] {
            out.extend((v as f32).to_le_bytes());
        }
        let (looks, place) = (word.looks(), word.place());
        let mut bits = u32::from(looks.bold) | u32::from(looks.italic) << 1 | u32::from(looks.underline) << 2 | u32::from(looks.strike) << 3;
        bits |= u32::from(looks.raised & 3) << 4 | u32::from(looks.align & 3) << 6 | u32::from(looks.color.is_some()) << 8;
        let [r, g, b] = looks.color.unwrap_or_default();
        out.extend(bits.to_le_bytes());
        out.extend(looks.size.to_le_bytes());
        out.extend(u32::from_be_bytes([0, r, g, b]).to_le_bytes());
        out.extend(number(looks.font.len()).to_le_bytes());
        out.extend(number(looks.style.len()).to_le_bytes());
        let mut boxes = word.selection();
        boxes.truncate(MAX_RECTS);
        for (page, [x0, y0, x1, y1]) in &boxes {
            out.extend(number(*page).to_le_bytes());
            push_rect(&mut out, *x0, *y0, *x1, *y1);
        }
        for text in [&place, &looks.font, &looks.style] {
            out.extend_from_slice(text.as_bytes());
        }
        let flags = u32::from(word.writable()) | u32::from(word.changed()) << 1;
        Ok((Msg::new(OP_PEN_REPLY, number(place.len()), number(boxes.len()), flags, 0), Some(sealed("preview-pen", &out)?)))
    }

    fn info(&self) -> Msg {
        let (w, h) = self.word.size(0).unwrap_or_default();
        Msg::new(OP_INFO_REPLY, KIND_WORD, number(self.word.count()), centi_points(w), centi_points(h))
    }

    fn size(&self, page: u32) -> Result<(f64, f64), u32> {
        self.word.size(page as usize).ok_or(ERR_RANGE)
    }

    fn sizes(&self, first: u32) -> Reply {
        let pages = number(self.word.count());
        if first >= pages {
            return Err(ERR_RANGE);
        }
        let end = pages.min(first.saturating_add(MAX_SIZES));
        let mut bytes = Vec::with_capacity((end - first) as usize * 8);
        for page in first..end {
            let (w, h) = self.size(page)?;
            #[allow(clippy::cast_possible_truncation)]
            for side in [w as f32, h as f32] {
                bytes.extend_from_slice(&side.to_le_bytes());
            }
        }
        Ok((Msg::new(OP_SIZES_REPLY, first, end - first, 0, 0), Some(sealed("preview-sizes", &bytes)?)))
    }

    fn render(&mut self, page: u32, width: u32, max_height: u32) -> Reply {
        let (index, turn) = Turn::split(page);
        let (pw, ph) = turn.size(self.size(index)?);
        if width == 0 || width > MAX_WIDTH || pw <= 0.0 || ph <= 0.0 {
            return Err(ERR_TOO_LARGE);
        }
        let scale = f64::from(width) / pw;
        #[allow(clippy::cast_possible_truncation, clippy::cast_sign_loss)]
        let height = (ph * scale).ceil().max(1.0) as u32;
        if height > MAX_HEIGHT.min(max_height.max(1)) {
            return Err(ERR_TOO_LARGE);
        }
        self.draw(index, turn, scale, [0, 0, width, height])
    }

    fn render_tile(&mut self, page: u32, page_width: u32, [x, y, w, h]: [u32; 4]) -> Reply {
        let (index, turn) = Turn::split(page);
        let (pw, ph) = turn.size(self.size(index)?);
        if page_width == 0 || page_width > MAX_TILE_SCALE_WIDTH || w == 0 || h == 0 || w > MAX_TILE || h > MAX_TILE || pw <= 0.0 || ph <= 0.0 {
            return Err(ERR_TOO_LARGE);
        }
        let scale = f64::from(page_width) / pw;
        if x >= page_width || f64::from(y) >= ph * scale {
            return Err(ERR_RANGE);
        }
        self.draw(index, turn, scale, [x, y, w, h])
    }

    fn draw(&mut self, index: u32, turn: Turn, scale: f64, [x, y, w, h]: [u32; 4]) -> Reply {
        let size = self.size(index)?;
        let m = turn.matrix(size);
        let place = [
            m.xx() * scale,
            m.yx() * scale,
            m.xy() * scale,
            m.yy() * scale,
            m.x0() * scale - f64::from(x),
            m.y0() * scale - f64::from(y),
        ];
        let mut data = self.word.draw(index as usize, place, w, h).ok_or(ERR_DECODE)?;
        let stride = w * 4;
        if self.paper != Paper::White {
            let word = &self.word;
            let photos = self.photos.entry(index).or_insert_with(|| word.photos(index as usize));
            let keep: Vec<_> = photos.iter().map(|&area| pixels(turn.area(area, size), scale, x, y, w, h)).collect();
            self.paper.apply(&mut data, stride as usize, w as usize, &keep);
        }
        Ok((Msg::new(OP_PAGE, index, w, h, stride), Some(sealed("preview-page", &data)?)))
    }

    /// The first page fitted in a `size` x `size` box, as PNG (the freedesktop thumbnailer contract).
    ///
    /// # Errors
    /// `ERR_RANGE` without pages, `ERR_TOO_LARGE` for a size over `MAX_THUMBNAIL`, `ERR_DECODE` when writing fails.
    pub fn thumbnail_png(&self, size: u32, out: &mut impl Write) -> Result<(), u32> {
        let (pw, ph) = self.size(0)?;
        if size == 0 || size > MAX_THUMBNAIL || pw <= 0.0 || ph <= 0.0 {
            return Err(ERR_TOO_LARGE);
        }
        let scale = f64::from(size) / pw.max(ph);
        #[allow(clippy::cast_possible_truncation, clippy::cast_sign_loss)]
        let side = |length: f64| ((length * scale).round() as u32).max(1);
        let (w, h) = (side(pw), side(ph));
        let data = self.word.draw(0, [scale, 0.0, 0.0, scale, 0.0, 0.0], w, h).ok_or(ERR_DECODE)?;
        let whole = |length: u32| i32::try_from(length).map_err(|_| ERR_TOO_LARGE);
        let surface =
            cairo::ImageSurface::create_for_data(data, cairo::Format::Rgb24, whole(w)?, whole(h)?, whole(w * 4)?).map_err(|_| ERR_DECODE)?;
        surface.write_to_png(out).map_err(|_| ERR_DECODE)
    }

    fn letters(&mut self, index: u32) -> Result<Option<&Letters>, u32> {
        self.size(index)?;
        if self.letters.as_ref().is_none_or(|(at, _)| *at != index) {
            let read = self.word.letters(index as usize);
            self.letters = Some((index, Letters::new(&read.text, read.boxes)));
        }
        Ok(self.letters.as_ref().and_then(|(_, l)| l.as_ref()))
    }

    fn find(&mut self, index: u32, query: &[u8]) -> Reply {
        let query = std::str::from_utf8(query).ok().filter(|q| !q.trim().is_empty()).ok_or(ERR_BAD_REQUEST)?;
        let found = self.letters(index)?.map(|l| l.find(query)).unwrap_or_default();
        let mut rects = Vec::new();
        for [x0, y0, x1, y1] in found.into_iter().take(MAX_RECTS) {
            push_rect(&mut rects, x0, y0, x1, y1);
        }
        let count = number(rects.len() / 16);
        let fd = if count > 0 { Some(sealed("preview-find", &rects)?) } else { None };
        Ok((Msg::new(OP_FIND_REPLY, index, count, 0, 0), fd))
    }

    fn select(&mut self, index: u32, unit: u32, area: &[u8]) -> Reply {
        let unit = match unit {
            SELECT_GLYPH => Unit::Letter,
            SELECT_WORD => Unit::Word,
            SELECT_LINE => Unit::Line,
            _ => return Err(ERR_BAD_REQUEST),
        };
        let v: Vec<f64> = area.as_chunks::<4>().0.iter().map(|c| f64::from(f32::from_le_bytes(*c))).collect();
        if area.len() != 16 || v.iter().any(|x| !x.is_finite()) {
            return Err(ERR_BAD_REQUEST);
        }
        let (text, mut lines) = match self.letters(index)? {
            Some(page) => {
                let taken = page.between((v[0], v[1]), (v[2], v[3]), unit);
                (page.text(taken.clone()), page.areas(taken))
            }
            None => (String::new(), Vec::new()),
        };
        lines.truncate(MAX_RECTS);
        let mut out = Vec::new();
        for [x0, y0, x1, y1] in &lines {
            push_rect(&mut out, *x0, *y0, *x1, *y1);
        }
        out.extend_from_slice(text.as_bytes());
        let fd = if out.is_empty() { None } else { Some(sealed("preview-select", &out)?) };
        Ok((Msg::new(OP_SELECT_REPLY, number(text.len()), number(lines.len()), 0, 0), fd))
    }

    fn links(&mut self, index: u32) -> Reply {
        self.size(index)?;
        let (mut rows, mut addresses, mut count) = (Vec::new(), Vec::new(), 0);
        for link in self.word.links(index as usize).into_iter().take(MAX_RECTS) {
            let (kind, value, down) = match &link.goes {
                Goes::Page(page, down) => (LINK_PAGE, number(*page), *down),
                Goes::Address(to) => (LINK_URI, number(to.len()), None),
            };
            let [x0, y0, x1, y1] = link.area;
            push_rect(&mut rows, x0, y0, x1, y1);
            #[allow(clippy::cast_possible_truncation)]
            let down = down.map_or(-1.0, |d| d as f32);
            for v in [kind, value, 0, down.to_bits()] {
                rows.extend_from_slice(&v.to_le_bytes());
            }
            if let Goes::Address(to) = &link.goes {
                addresses.extend_from_slice(to.as_bytes());
            }
            count += 1;
        }
        rows.extend(addresses);
        let fd = if count > 0 { Some(sealed("preview-links", &rows)?) } else { None };
        Ok((Msg::new(OP_LINKS_REPLY, index, count, 0, 0), fd))
    }

    fn outline(&mut self) -> Reply {
        let chapters: Vec<_> = self
            .word
            .outline()
            .into_iter()
            .enumerate()
            .map(|(at, c)| andromeda_pdf::outline::Chapter {
                own: Some((number(at + 1), 0)),
                depth: c.depth,
                title: c.title,
                at: c.page.map(|(page, down)| (page, Some(down))),
            })
            .collect();
        let (count, fd) = crate::outline::listed(&chapters)?;
        Ok((Msg::new(OP_OUTLINE_REPLY, 0, count, 0, 0), fd))
    }
}
