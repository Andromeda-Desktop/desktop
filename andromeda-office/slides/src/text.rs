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

/// A slide's characters in reading order with a box for each; a line end between lines has an empty one.
#[derive(Default)]
pub struct Letters {
    pub text: String,
    pub boxes: Vec<super::Area>,
}

impl super::Slides {
    #[must_use]
    pub fn letters(&self, slide: usize) -> Letters {
        let mut out = Letters::default();
        for placed in deckcraft_render::place_slide(&self.deck, slide).texts {
            letters_of(&placed.layout, placed.transform, &mut out);
        }
        out
    }
}

/// The letters line by line from what is laid out, in the order they were typed.
fn letters_of(layout: &deckcraft_text::TextLayout, to_slide: Affine, out: &mut Letters) {
    // What the text says, by paragraph and place in it. Formulas stand on their first place.
    let mut said: std::collections::BTreeMap<(usize, usize), Vec<char>> = std::collections::BTreeMap::new();
    for run in &layout.runs {
        for &(at, c) in &run.cells {
            let held = said.entry((run.para, at)).or_default();
            if held.is_empty() || run.formula {
                held.push(c);
            }
        }
    }
    for line in &layout.lines {
        if line.start == line.end {
            continue;
        }
        for (k, &(x0, x1)) in line.edges.iter().enumerate() {
            let held = said.get(&(line.para, line.start + k));
            let chars: &[char] = held.map_or(&[' '], |h| h.as_slice());
            if held.is_none() && x1 - x0 < 1e-6 {
                continue;
            }
            let step = (x1 - x0) / chars.len() as f64;
            for (n, c) in chars.iter().enumerate() {
                let r = to_slide.transform_rect_bbox(kurbo::Rect::new(x0 + step * n as f64, line.top, x0 + step * (n + 1) as f64, line.bottom));
                out.text.push(*c);
                out.boxes.push([r.x0, r.y0, r.x1, r.y1]);
            }
        }
        out.text.push('\n');
        out.boxes.push([0.0; 4]);
    }
}
