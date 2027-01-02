//! A PowerPoint file, opened and drawn by our own engine (`andromeda-office/slides`). It answers what a PDF does when the
//! window shows it: a slide for each page, their text, links and titles.

use crate::decode::{MAX_HEIGHT, MAX_RECTS, MAX_TILE, MAX_TILE_SCALE_WIDTH, MAX_WIDTH, centi_points, pixels, push_rect, sealed};
use crate::paper::Paper;
use crate::proto::{
    ERR_BAD_REQUEST, ERR_DAMAGED, ERR_DECODE, ERR_NOT_PDF, ERR_PASSWORD, ERR_RANGE, ERR_TOO_LARGE, KIND_SLIDES, LINK_PAGE, LINK_URI, MAX_SIZES,
    Msg, OP_FIND, OP_FIND_REPLY, OP_INFO, OP_INFO_REPLY, OP_LINKS, OP_LINKS_REPLY, OP_OUTLINE, OP_OUTLINE_REPLY, OP_PAGE, OP_RENDER,
    OP_RENDER_TILE, OP_SAVE, OP_SAVED, OP_SELECT, OP_SELECT_REPLY, OP_SIZES, OP_SIZES_REPLY, SELECT_GLYPH, SELECT_LINE, SELECT_WORD,
};
use crate::select::{Letters, Unit};
use crate::turn::Turn;
use crate::word::Reply;
use andromeda_slides::{Error, Goes, Slides};
use rustix::fd::OwnedFd;
use std::collections::HashMap;
use std::fs::File;
use std::io::{Read, Write};

/// A larger file is no document that somebody made; the ones with videos in them are the largest.
const MAX_FILE: u64 = 1 << 30;

pub struct SlidesFile {
    deck: Slides,
    bytes: Vec<u8>,
    paper: Paper,
    photos: HashMap<u32, Vec<[f64; 4]>>,
    /// Of the slide that was last asked for: a drag asks at every step.
    letters: Option<(u32, Option<Letters>)>,
}

/// Reads the list of fonts. Before the sandbox, which hides folders.
pub fn load_fonts() {
    andromeda_slides::load_fonts();
}

fn number(value: usize) -> u32 {
    u32::try_from(value).unwrap_or(u32::MAX)
}

impl SlidesFile {
    /// # Errors
    /// `ERR_PASSWORD` for a locked file, `ERR_NOT_PDF` for one that is no PowerPoint file, `ERR_DAMAGED` for a broken one.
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
        let deck = Slides::open_with(&bytes, password).map_err(|e| match e {
            Error::Password => ERR_PASSWORD,
            Error::NotSlides => ERR_NOT_PDF,
            Error::Damaged => ERR_DAMAGED,
        })?;
        Ok(Self { deck, bytes, paper: Paper::White, photos: HashMap::new(), letters: None })
    }

    pub fn set_paper(&mut self, paper: Paper) {
        self.paper = paper;
    }

    /// Answers a request.
    ///
    /// # Errors
    /// `ERR_*`.
    pub fn answer(&mut self, req: &Msg, payload: &[u8], fd: Option<OwnedFd>) -> Reply {
        match req.op {
            OP_INFO => Ok((self.info(), None)),
            OP_SIZES => self.sizes(req.a),
            OP_RENDER => self.render(req.a, req.b, req.c),
            OP_RENDER_TILE => self.render_tile(req.a, req.b, [req.c, req.d, req.e >> 16, req.e & 0xFFFF]),
            OP_FIND => self.find(req.a, payload),
            OP_SELECT => self.select(req.a, req.b, payload),
            OP_LINKS => self.links(req.a),
            OP_OUTLINE => self.outline(),
            OP_SAVE => {
                File::from(fd.ok_or(ERR_BAD_REQUEST)?).write_all(&self.bytes).map_err(|_| ERR_DECODE)?;
                Ok((Msg::new(OP_SAVED, 0, 0, 0, 0), None))
            }
            _ => Err(ERR_BAD_REQUEST),
        }
    }

    fn info(&self) -> Msg {
        let (w, h) = self.deck.size();
        Msg::new(OP_INFO_REPLY, KIND_SLIDES, number(self.deck.count()), centi_points(w), centi_points(h))
    }

    fn size(&self, slide: u32) -> Result<(f64, f64), u32> {
        if (slide as usize) < self.deck.count() { Ok(self.deck.size()) } else { Err(ERR_RANGE) }
    }

    fn sizes(&self, first: u32) -> Reply {
        let pages = number(self.deck.count());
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
        let mut data = self.deck.draw(index as usize, place, w, h).ok_or(ERR_DECODE)?;
        let stride = w * 4;
        if self.paper != Paper::White {
            let deck = &self.deck;
            let photos = self.photos.entry(index).or_insert_with(|| deck.photos(index as usize));
            let keep: Vec<_> = photos.iter().map(|&area| pixels(turn.area(area, size), scale, x, y, w, h)).collect();
            self.paper.apply(&mut data, stride as usize, w as usize, &keep);
        }
        Ok((Msg::new(OP_PAGE, index, w, h, stride), Some(sealed("preview-page", &data)?)))
    }

    fn letters(&mut self, index: u32) -> Result<Option<&Letters>, u32> {
        self.size(index)?;
        if self.letters.as_ref().is_none_or(|(at, _)| *at != index) {
            let read = self.deck.letters(index as usize);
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
        for link in self.deck.links(index as usize).into_iter().take(MAX_RECTS) {
            let (kind, value, down) = match &link.goes {
                Goes::Slide(slide) => (LINK_PAGE, number(*slide), None),
                Goes::Address(to) => (LINK_URI, number(to.len()), None),
            };
            let [x0, y0, x1, y1] = link.area;
            push_rect(&mut rows, x0, y0, x1, y1);
            #[allow(clippy::cast_possible_truncation)]
            let down = down.map_or(-1.0_f32, |d: f64| d as f32);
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
            .deck
            .outline()
            .into_iter()
            .enumerate()
            .filter(|(_, h)| !h.title.is_empty())
            .map(|(at, h)| andromeda_pdf::outline::Chapter { own: Some((number(at + 1), 0)), depth: h.depth, title: h.title, at: Some((h.slide, None)) })
            .collect();
        let (count, fd) = crate::outline::listed(&chapters)?;
        Ok((Msg::new(OP_OUTLINE_REPLY, 0, count, 0, 0), fd))
    }
}
