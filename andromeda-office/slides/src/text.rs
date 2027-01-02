//! What a slide says and where.

use kurbo::{Affine, Point};

/// A word as it stands on the slide: its box, its baseline, its text.
#[derive(Clone, Debug)]
pub struct Word {
    pub text: String,
    /// In points of the slide, along the line of an upright text.
    pub x0: f64,
    pub x1: f64,
    pub top: f64,
    pub bottom: f64,
    /// Where its first letter starts on the line it stands on, and how large it is.
    pub start: (f64, f64),
    pub size: f64,
}

impl super::Slides {
    /// The words of a slide, text box by text box.
    #[must_use]
    pub fn words(&self, slide: usize) -> Vec<Word> {
        let mut out = Vec::new();
        for placed in deckcraft_render::place_slide(&self.deck, slide).texts {
            words_of(&placed.layout, placed.transform, &mut out);
        }
        out
    }
}

fn words_of(layout: &deckcraft_text::TextLayout, to_slide: Affine, out: &mut Vec<Word>) {
    let mut open: Option<(Word, f64)> = None;
    for run in &layout.runs {
        let upem = run.face.upem.max(1.0);
        let (up, down) = (run.face.ascent * run.size / upem, run.face.descent.abs() * run.size / upem);
        for (i, (gid, x, y)) in run.glyphs.iter().enumerate() {
            let c = run.cells.get(i).map_or('•', |c| c.1);
            let wide = run.face.advance(*gid) * run.size / upem;
            // One word goes on where the next letter stands right behind the last.
            let follows = open.as_ref().is_some_and(|(_, end)| (x - end).abs() < run.size * 0.15);
            if c.is_whitespace() || !follows {
                out.extend(open.take().map(|o| o.0));
            }
            if c.is_whitespace() {
                continue;
            }
            let corners = [Point::new(*x, y - up), Point::new(x + wide, y - up), Point::new(*x, y + down), Point::new(x + wide, y + down)].map(|p| to_slide * p);
            let min = |f: fn(&Point) -> f64| corners.iter().map(f).fold(f64::INFINITY, f64::min);
            let max = |f: fn(&Point) -> f64| corners.iter().map(f).fold(f64::NEG_INFINITY, f64::max);
            let (x0, x1, top, bottom) = (min(|p| p.x), max(|p| p.x), min(|p| p.y), max(|p| p.y));
            match &mut open {
                Some((w, end)) => {
                    w.text.push(c);
                    w.x0 = w.x0.min(x0);
                    w.x1 = w.x1.max(x1);
                    w.top = w.top.min(top);
                    w.bottom = w.bottom.max(bottom);
                    *end = x + wide;
                }
                None => open = Some((Word { text: c.to_string(), x0, x1, top, bottom, start: { let p = to_slide * Point::new(*x, *y); (p.x, p.y) }, size: run.size }, x + wide)),
            }
        }
    }
    out.extend(open.map(|o| o.0));
}
