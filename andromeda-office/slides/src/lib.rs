//! PowerPoint files for Andromeda: opened, drawn slide by slide as PowerPoint does, read and searched.
//! The parts under `../engine` do the work; this is what the Viewer's helper asks.

pub mod text;

use deckcraft_fonts::FontDb;
use deckcraft_model::text::{Action, RunKind, safe_url};
use deckcraft_model::{Presentation, Shape, ShapeKind};
use kurbo::Affine;
use deckcraft_render::{RenderOpts, render_slide};

/// A box in points from the top left of its slide: x0, y0, x1, y1.
pub type Area = [f64; 4];

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Error {
    /// It is locked, and no password or a wrong one came with it.
    Password,
    /// Not a PowerPoint file at all.
    NotSlides,
    Damaged,
}

/// Where a link leads.
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum Goes {
    Slide(usize),
    Address(String),
}

pub struct Link {
    pub area: Area,
    pub goes: Goes,
}

pub struct Heading {
    pub title: String,
    pub depth: u32,
    pub slide: usize,
}

pub struct Slides {
    deck: Presentation,
}

/// Reads the list of installed fonts. Before a sandbox that hides folders.
pub fn load_fonts() {
    FontDb::global().load_system_fonts();
}

fn is_old(bytes: &[u8]) -> bool {
    bytes.starts_with(&[0xd0, 0xcf, 0x11, 0xe0, 0xa1, 0xb1, 0x1a, 0xe1])
}

impl Slides {
    /// Opens a PowerPoint file: .pptx and its kin, and .ppt.
    ///
    /// # Errors
    /// What is wrong with it.
    pub fn open(bytes: &[u8]) -> Result<Self, Error> {
        Self::open_with(bytes, None)
    }

    /// Opens one that may be locked.
    ///
    /// # Errors
    /// What is wrong with it; `Password` also for a wrong one.
    pub fn open_with(bytes: &[u8], password: Option<&str>) -> Result<Self, Error> {
        let deck = if is_old(bytes) {
            if deckcraft_pptx::is_encrypted(bytes) {
                let open = craft_offcrypto::decrypt(bytes, Some(password.ok_or(Error::Password)?)).map_err(|_| Error::Password)?;
                return Self::open_with(&open, None);
            }
            deckcraft_ppt::import(bytes).map_err(|_| Error::Damaged)?
        } else if bytes.starts_with(b"PK") {
            deckcraft_pptx::import(bytes).map_err(|_| Error::Damaged)?
        } else {
            return Err(Error::NotSlides);
        };
        Ok(Self { deck })
    }

    #[must_use]
    pub fn count(&self) -> usize {
        self.deck.slides.len()
    }

    /// Width and height of every slide in points.
    #[must_use]
    pub fn size(&self) -> (f64, f64) {
        (self.deck.slide_size.width, self.deck.slide_size.height)
    }

    #[must_use]
    pub fn hidden(&self, slide: usize) -> bool {
        self.deck.slides.get(slide).is_some_and(|s| s.hidden)
    }

    /// Dates that keep themselves up to date show the day the file was saved instead: to hold slides against pages
    /// made that day.
    pub fn keep_dates(&mut self) {
        fn keep(shapes: &mut [Shape]) {
            for s in shapes {
                for p in s.text.iter_mut().flat_map(|t| &mut t.paragraphs) {
                    for r in &mut p.runs {
                        if matches!(&r.kind, RunKind::Field { field } if field.starts_with("datetime")) {
                            r.kind = RunKind::Text;
                        }
                    }
                }
                if let ShapeKind::Group { children, .. } = &mut s.kind {
                    keep(children);
                }
            }
        }
        for s in &mut self.deck.slides {
            keep(&mut std::sync::Arc::make_mut(s).shapes);
        }
    }

    #[must_use]
    pub fn deck(&self) -> &Presentation {
        &self.deck
    }

    /// Draws a part of a slide, `w` by `h` pixels. `place` takes points of the slide to those pixels, as cairo's matrix
    /// does: xx, yx, xy, yy, x0, y0. What comes back is cairo's ARGB32: blue, green, red, alpha, premultiplied.
    #[must_use]
    pub fn draw(&self, slide: usize, place: [f64; 6], w: u32, h: u32) -> Option<Vec<u8>> {
        if slide >= self.count() {
            return None;
        }
        let scale = (place[0] * place[3] - place[1] * place[2]).abs().sqrt();
        let mut drawn = render_slide(&self.deck, slide, &RenderOpts { scale, place: Some(Affine::new(place)), size: Some((w, h)), ..RenderOpts::default() });
        if (drawn.width, drawn.height) != (w, h) {
            return None;
        }
        for pixel in drawn.pixels.as_chunks_mut::<4>().0 {
            pixel.swap(0, 2);
        }
        Some(drawn.pixels)
    }

    /// The links of a slide.
    #[must_use]
    pub fn links(&self, slide: usize) -> Vec<Link> {
        let last = self.count().saturating_sub(1);
        let goes = |action: &Action| {
            Some(match action {
                Action::Url { url } if safe_url(url) => Goes::Address(url.trim().to_owned()),
                Action::Slide { slide } => Goes::Slide(self.deck.slides.iter().position(|s| s.id == *slide)?),
                Action::NextSlide => Goes::Slide((slide + 1).min(last)),
                Action::PreviousSlide => Goes::Slide(slide.saturating_sub(1)),
                Action::FirstSlide => Goes::Slide(0),
                Action::LastSlide => Goes::Slide(last),
                _ => return None,
            })
        };
        let placed = deckcraft_render::place_slide(&self.deck, slide);
        // The one on top first.
        placed.links.iter().rev().filter_map(|l| Some(Link { area: [l.rect.x0, l.rect.y0, l.rect.x1, l.rect.y1], goes: goes(&l.link.action)? })).collect()
    }

    /// What each slide is called, and the sections they are in.
    #[must_use]
    pub fn outline(&self) -> Vec<Heading> {
        let sections = &self.deck.sections;
        let mut out = Vec::new();
        for (i, slide) in self.deck.slides.iter().enumerate() {
            if let Some(s) = sections.iter().find(|s| s.slides.first() == Some(&slide.id)) {
                out.push(Heading { title: s.name.clone(), depth: 0, slide: i });
            }
            let title = slide.title().split_whitespace().collect::<Vec<_>>().join(" ");
            out.push(Heading { title, depth: u32::from(!sections.is_empty()), slide: i });
        }
        out
    }

    /// The places of the photos on a slide.
    #[must_use]
    pub fn photos(&self, slide: usize) -> Vec<Area> {
        let Some(s) = self.deck.slides.get(slide) else { return Vec::new() };
        let placed = deckcraft_render::place_slide(&self.deck, slide);
        let photo = |id| deckcraft_model::find_shape(&s.shapes, id).is_some_and(|s| matches!(s.kind, ShapeKind::Picture { .. } | ShapeKind::Media(_)));
        placed.shapes.iter().filter(|p| photo(p.id)).map(|p| [p.rect.x0, p.rect.y0, p.rect.x1, p.rect.y1]).collect()
    }

    /// A slide as a picture, `scale` pixels to the point.
    #[must_use]
    pub fn picture(&self, slide: usize, scale: f64) -> deckcraft_render::Image {
        render_slide(&self.deck, slide, &RenderOpts { scale, ..RenderOpts::default() })
    }
}
