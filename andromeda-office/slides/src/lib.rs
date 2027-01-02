//! PowerPoint files for Andromeda: opened, drawn slide by slide as PowerPoint does, read and searched.
//! The parts under `../engine` do the work; this is what the Viewer's helper asks.

pub mod text;

use deckcraft_fonts::FontDb;
use deckcraft_model::text::RunKind;
use deckcraft_model::{Presentation, Shape, ShapeKind};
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
        let deck = if is_old(bytes) {
            if deckcraft_pptx::is_encrypted(bytes) {
                return Err(Error::Password);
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

    /// A slide as a picture, `scale` pixels to the point.
    #[must_use]
    pub fn picture(&self, slide: usize, scale: f64) -> deckcraft_render::Image {
        render_slide(&self.deck, slide, &RenderOpts { scale, ..RenderOpts::default() })
    }
}
