//! The letters of a page, and its links and photos, from what is drawn on it.

use crate::Area;
use wordcraft_layout::display::Draw;
use wordcraft_doc::props::TextDirection;

/// A page's text in reading order with a box for each character; lines end in '\n'.
#[derive(Clone, Debug, Default, PartialEq)]
pub struct Letters {
    pub text: String,
    pub boxes: Vec<Area>,
}

/// How a part that is drawn turned goes onto the page.
#[derive(Clone, Copy)]
struct Turn([f64; 6]);

impl Turn {
    const NONE: Self = Self([1.0, 0.0, 0.0, 1.0, 0.0, 0.0]);

    fn then(self, m: [f64; 6]) -> Self {
        let Self(o) = self;
        Self([
            o[0] * m[0] + o[2] * m[1],
            o[1] * m[0] + o[3] * m[1],
            o[0] * m[2] + o[2] * m[3],
            o[1] * m[2] + o[3] * m[3],
            o[0] * m[4] + o[2] * m[5] + o[4],
            o[1] * m[4] + o[3] * m[5] + o[5],
        ])
    }

    fn area(self, [x0, y0, x1, y1]: Area) -> Area {
        let Self(m) = self;
        let corner = |x: f64, y: f64| (m[0] * x + m[2] * y + m[4], m[1] * x + m[3] * y + m[5]);
        let all = [corner(x0, y0), corner(x1, y0), corner(x0, y1), corner(x1, y1)];
        all.iter().fold([f64::MAX, f64::MAX, f64::MIN, f64::MIN], |a, c| [a[0].min(c.0), a[1].min(c.1), a[2].max(c.0), a[3].max(c.1)])
    }
}

/// Every drawing of text or a picture with where it goes, parts inside parts included.
fn each<'a>(draws: &'a [Draw], turn: Turn, f: &mut dyn FnMut(&'a Draw, Turn)) {
    for d in draws {
        match d {
            Draw::Figure { draws, .. } => each(draws, turn, f),
            Draw::Clip { items, .. } | Draw::Cut { items, .. } => each(items, turn, f),
            Draw::Turned { x, y, turn: way, items } => {
                let (x, y) = (f64::from(*x), f64::from(*y));
                let m = match way {
                    TextDirection::Down => [0.0, 1.0, -1.0, 0.0, x, y],
                    TextDirection::Up => [0.0, -1.0, 1.0, 0.0, x, y],
                    TextDirection::Horizontal => [1.0, 0.0, 0.0, 1.0, x, y],
                };
                each(items, turn.then(m), f);
            }
            Draw::Rotated { cx, cy, spin, items } => each(items, turn.then(spin.matrix(*cx, *cy).map(f64::from)), f),
            _ => f(d, turn),
        }
    }
}

/// The letters. Words drawn in several pieces run on; another line, or a wide gap, ends with a line end.
#[must_use]
pub fn letters(draws: &[Draw]) -> Letters {
    let mut out = Letters::default();
    // The end and the baseline of the last piece, and how large it is.
    let mut last: Option<(f64, f64, f64)> = None;
    each(draws, Turn::NONE, &mut |d, turn| {
        let Draw::Glyphs { face, size, glyphs, text, ranges, x_scale, .. } = d else { return };
        if glyphs.is_empty() || text.is_empty() {
            return;
        }
        let face = face.get();
        let (upem, size) = (face.units_per_em().max(1.0), f64::from(*size));
        let (up, down) = (face.ascent / upem * size, face.descent.abs() / upem * size);
        let wide = |gid: u32| face.advance(gid) / upem * size * f64::from(*x_scale);
        let chars: Vec<(usize, char)> = text.char_indices().collect();
        let mut boxes: Vec<Option<Area>> = vec![None; chars.len()];
        // Letters with a tab's gap after them.
        let mut gaps = vec![false; chars.len()];
        for (i, &(gid, x, y)) in glyphs.iter().enumerate() {
            let (x, y) = (f64::from(x), f64::from(y));
            // A glyph's width on the page, its share of spread-out text included.
            let mut w = wide(gid);
            let mut gap = false;
            if let Some(&(_, next, _)) = glyphs.get(i + 1) {
                let step = f64::from(next) - x;
                gap = step > w + 0.3 * size;
                if step > 0.0 && !gap {
                    w = step;
                }
            }
            let held: Vec<usize> = match ranges.get(i) {
                Some(r) => (0..chars.len()).filter(|&c| r.contains(&chars[c].0)).collect(),
                None => vec![i.min(chars.len() - 1)],
            };
            if let Some(gap_after) = held.last().and_then(|c| gaps.get_mut(*c)) {
                *gap_after = gap;
            }
            let share = w / held.len().max(1) as f64;
            for (n, c) in held.iter().enumerate() {
                let b = [x + share * n as f64, y - up, x + share * (n + 1) as f64, y + down];
                boxes[*c] = Some(boxes[*c].map_or(b, |a| [a[0].min(b[0]), a[1].min(b[1]), a[2].max(b[2]), a[3].max(b[3])]));
            }
        }
        let first = boxes.iter().flatten().next().copied().unwrap_or([0.0; 4]);
        let line = f64::from(glyphs[0].2);
        if let Some((end, base, tall)) = last {
            let reach = tall.max(size);
            let on = (line - base).abs() < 0.6 * reach && first[0] > end - 2.0 * reach && first[0] - end < 1.5 * reach;
            let back = (line - base).abs() < 0.6 * reach && first[0] <= end && first[0] > end - 60.0 * reach;
            if !(on || back) && !out.text.ends_with('\n') {
                out.text.push('\n');
                out.boxes.push([0.0; 4]);
            } else if on && first[0] - end > 0.2 * size && !out.text.ends_with(char::is_whitespace) {
                out.text.push(' ');
                out.boxes.push(turn.area([end, first[1], first[0], first[3]]));
            }
        }
        let mut at = first;
        for (i, ((_, c), b)) in chars.iter().zip(&boxes).enumerate() {
            at = b.unwrap_or([at[2], at[1], at[2], at[3]]);
            out.text.push(if *c == '\n' { ' ' } else { *c });
            out.boxes.push(turn.area(at));
            let next = boxes.get(i + 1).copied().flatten().filter(|n| gaps[i] && !c.is_whitespace() && n[0] > at[2]);
            if let Some(next) = next.filter(|_| chars.get(i + 1).is_some_and(|c| !c.1.is_whitespace())) {
                out.text.push(' ');
                out.boxes.push(turn.area([at[2], at[1], next[0], at[3]]));
            }
        }
        last = Some((at[2], line, size));
    });
    out
}

/// The links: the area of each piece and what it goes to.
#[must_use]
pub fn links(draws: &[Draw]) -> Vec<(Area, String)> {
    let mut out: Vec<(Area, String)> = Vec::new();
    each(draws, Turn::NONE, &mut |d, turn| {
        let (area, to) = match d {
            Draw::Glyphs { link: Some(to), .. } => {
                let found = letters(std::slice::from_ref(d));
                let Some(area) = found.boxes.iter().copied().reduce(join) else { return };
                (area, to)
            }
            Draw::Image { rect, link: Some(to), .. } => (area(rect), to),
            _ => return,
        };
        let area = turn.area(area);
        // Pieces of one link in one line are one.
        if let Some((held, same)) = out.last_mut()
            && same == to && (held[1] - area[1]).abs() < 4.0 && area[0] - held[2] < 12.0 && area[0] >= held[0]
        {
            *held = join(*held, area);
            return;
        }
        out.push((area, to.clone()));
    });
    out
}

/// Where its pictures are.
#[must_use]
pub fn photos(draws: &[Draw]) -> Vec<Area> {
    let mut out = Vec::new();
    each(draws, Turn::NONE, &mut |d, turn| {
        if let Draw::Image { rect, .. } = d {
            out.push(turn.area(area(rect)));
        }
    });
    out
}

fn area(r: &wordcraft_geom::Rect) -> Area {
    [r.x, r.y, r.right(), r.bottom()].map(f64::from)
}

fn join(a: Area, b: Area) -> Area {
    [a[0].min(b[0]), a[1].min(b[1]), a[2].max(b[2]), a[3].max(b[3])]
}
