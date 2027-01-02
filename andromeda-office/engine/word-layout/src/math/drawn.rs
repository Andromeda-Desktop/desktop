//! Brackets and root signs as tall as what they hold, drawn with strokes: for a math font that has
//! no tall forms of them, or none at all.

use super::bx::Bx;
use super::{MItem, Rgb};

/// How many strokes a bend is drawn with.
const BEND: usize = 14;

struct Pen {
    color: Rgb,
    items: Vec<MItem>,
}

impl Pen {
    fn line(&mut self, from: (f32, f32), to: (f32, f32), width: f32) {
        self.items.push(MItem::Line { x0: from.0, y0: from.1, x1: to.0, y1: to.1, width, color: self.color, dotted: false });
    }

    /// A curve through `at(0)` to `at(1)`, `width` wide there.
    fn curve(&mut self, at: impl Fn(f32) -> (f32, f32), width: impl Fn(f32) -> f32) {
        for i in 0..BEND {
            let (a, b) = (i as f32 / BEND as f32, (i + 1) as f32 / BEND as f32);
            // Each runs a little into the next: no gaps on the outer side of a bend.
            let over = if i + 1 < BEND { 0.15 / BEND as f32 } else { 0.0 };
            self.line(at(a), at(b + over), width((a + b) / 2.0));
        }
    }
}

/// The bracket `c`, `h` tall with its bottom at 0, for text of `size`; nothing for another sign.
pub(super) fn bracket(c: char, h: f32, size: f32, color: Rgb) -> Option<Bx> {
    if !(h.is_finite() && size.is_finite() && h > 0.0 && size > 0.0) {
        return None;
    }
    let mut pen = Pen { color, items: Vec::new() };
    let t = (size * 0.05).max(0.35);
    let w = size * 0.39;
    // Opening ones, and their mirror images.
    let (open, mirrored) = match c {
        '(' | '[' | '{' | '⌈' | '⌊' | '⟨' | '〈' | '|' | '∣' | '‖' | '∥' => (c, false),
        ')' => ('(', true),
        ']' => ('[', true),
        '}' => ('{', true),
        '⌉' => ('⌈', true),
        '⌋' => ('⌊', true),
        '⟩' | '〉' => ('⟨', true),
        _ => return None,
    };
    let at = |x: f32, y: f32| (if mirrored { (1.0 - x) * w } else { x * w }, y);
    match open {
        '(' => pen.curve(|k| at(0.85 - 0.6 * (std::f32::consts::PI * k).sin(), h * k), |k| t * (0.55 + 0.9 * (std::f32::consts::PI * k).sin())),
        '[' | '⌈' | '⌊' => {
            pen.line(at(0.35, 0.0), at(0.35, h), t);
            if open != '⌊' {
                pen.line(at(0.35, h - t / 2.0), at(0.85, h - t / 2.0), t);
            }
            if open != '⌈' {
                pen.line(at(0.35, t / 2.0), at(0.85, t / 2.0), t);
            }
        }
        '{' => {
            let r = (h / 4.0).min(size * 0.3);
            let turn = std::f32::consts::FRAC_PI_2;
            for up in [1.0f32, -1.0] {
                let y = |from_end: f32| if up > 0.0 { h - from_end } else { from_end };
                // From the tip into the stem, and from the stem out to the middle.
                pen.curve(|k| at(0.85 - 0.35 * (turn * k).sin(), y(r * (1.0 - (turn * k).cos()))), |k| t * (0.6 + 0.6 * k));
                pen.line(at(0.5, y(r)), at(0.5, y(h / 2.0 - r)), t * 1.2);
                pen.curve(|k| at(0.5 - 0.35 * (1.0 - (turn * k).cos()), y(h / 2.0 - r + r * (turn * k).sin())), |k| t * (1.2 - 0.6 * k));
            }
        }
        '⟨' | '〈' => {
            pen.line(at(0.85, h), at(0.25, h / 2.0), t);
            pen.line(at(0.25, h / 2.0), at(0.85, 0.0), t);
        }
        '‖' | '∥' => {
            pen.line(at(0.3, 0.0), at(0.3, h), t);
            pen.line(at(0.7, 0.0), at(0.7, h), t);
        }
        _ => pen.line(at(0.5, 0.0), at(0.5, h), t),
    }
    Some(Bx { w, a: h, items: pen.items, ..Default::default() })
}

/// A root sign `h` tall with its bottom at 0: its right edge meets the rule over the root.
pub(super) fn root(h: f32, size: f32, rule: f32, color: Rgb) -> Option<Bx> {
    if !(h.is_finite() && size.is_finite() && h > 0.0 && size > 0.0) {
        return None;
    }
    let mut pen = Pen { color, items: Vec::new() };
    let (w, t) = (size * 0.72, (size * 0.045).max(0.35));
    let knee = (h * 0.55).min(size * 0.75);
    pen.line((w * 0.05, knee * 0.86), (w * 0.22, knee), t);
    pen.line((w * 0.2, knee), (w * 0.46, t), t * 2.0);
    pen.line((w * 0.46, 0.0), (w, h - rule / 2.0), t);
    Some(Bx { w, a: h, items: pen.items, ..Default::default() })
}
