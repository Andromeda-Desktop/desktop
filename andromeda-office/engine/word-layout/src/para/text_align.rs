//! `w:textAlignment`: which line the texts and pictures of a line are lined up on. Measured in
//! Word with pictures of 12 to 60 pt beside text of 12 to 40 pt in several fonts and spacings:
//! - top: the tops of the letters' boxes, the line gap left out, and of the pictures;
//! - bottom: half a text's descent below its baseline, and the pictures' bottoms;
//! - center: the middles. The tallest sets it (a picture's own, a text's without its line gap)
//!   and the others' boxes, their line gap with them, are centred on it.

use super::grid::Grid;
use super::lines::Measure;
use super::model::{ClKind, StyleRun};
use super::{LineSpacing, ParaLayout};
use wordcraft_doc::props::TextAlignment;

/// How far below the line it is lined up on a text's baseline (a picture's bottom) is, and how far
/// it reaches above and below that line.
#[derive(Clone, Copy)]
struct Placed {
    down: f32,
    above: f32,
    below: f32,
}

/// The text of one format: its ascent with the line gap, its descent, and the gaps above and below its letters' box.
#[derive(Clone, Copy)]
struct Text {
    asc: f32,
    desc: f32,
    gap: f32,
    gap_below: f32,
}

impl Text {
    fn of(st: &StyleRun) -> Text {
        // Half of an East Asian font's taller line is below its letters.
        let (gap, gap_below) = if st.asian_line { ((st.ascent + st.descent) * 0.3 / 2.6, (st.ascent + st.descent) * 0.3 / 2.6) } else { (st.gap, 0.0) };
        Text { asc: st.ascent, desc: st.descent, gap, gap_below }
    }
    fn height(&self) -> f32 {
        self.asc + self.desc
    }
    /// The middle of the letters' box above the baseline.
    fn middle(&self) -> f32 {
        self.asc - self.height() / 2.0 - (self.gap - self.gap_below) / 2.0
    }
}

fn place_text(t: Text, align: TextAlignment, tallest: Option<Text>, text_led: bool) -> Placed {
    match align {
        TextAlignment::Top => Placed { down: t.asc - t.gap, above: t.gap, below: t.asc - t.gap + t.desc },
        TextAlignment::Bottom => Placed { down: -t.desc / 2.0, above: t.asc + t.desc / 2.0, below: t.desc / 2.0 },
        TextAlignment::Center => {
            let half = t.height() / 2.0;
            // Texts as tall as the tallest share its baseline.
            let down = match tallest.filter(|h| text_led && h.height() / 2.0 - half <= 0.025) {
                Some(h) => h.middle(),
                None => t.asc - half,
            };
            Placed { down, above: half, below: half }
        }
        _ => Placed { down: 0.0, above: t.asc, below: t.desc },
    }
}

fn place_picture(h: f32, align: TextAlignment) -> Placed {
    match align {
        TextAlignment::Top => Placed { down: h, above: 0.0, below: h },
        TextAlignment::Center => Placed { down: h / 2.0, above: h / 2.0, below: h / 2.0 },
        _ => Placed { down: 0.0, above: h, below: 0.0 },
    }
}

/// Moves what is on the line of clusters `range` up or down to where `w:textAlignment` has it, and
/// gives a line with pictures the height that takes. `top` is the line's, `mark` the paragraph mark's format.
pub(super) fn align_text(pl: &mut ParaLayout, range: (usize, usize), v: &mut Measure, (top, mark, grid): (f32, u32, Option<&Grid>)) {
    let align = match pl.rp.text_alignment {
        Some(a @ (TextAlignment::Top | TextAlignment::Center | TextAlignment::Bottom)) => a,
        _ => return,
    };
    let spacing = pl.rp.line_spacing;
    let mut texts: Vec<(u32, Text)> = Vec::new();
    let mut picture = 0.0f32;
    for c in pl.clusters.get(range.0..range.1).into_iter().flatten() {
        match c.kind {
            ClKind::Text if !texts.iter().any(|t| t.0 == c.style) => {
                texts.extend(pl.styles.get(c.style as usize).map(|st| (c.style, Text::of(st))));
            }
            // An equation keeps its baseline, and all beside it.
            ClKind::Object(o) if pl.maths.iter().any(|(k, _)| *k == o) => return,
            ClKind::Object(_) => picture = picture.max(c.obj_h + c.obj_d),
            _ => {}
        }
    }
    if texts.is_empty() && picture <= 0.0 {
        texts.extend(pl.styles.get(mark as usize).map(|st| (mark, Text::of(st))));
    }
    if align == TextAlignment::Top && picture <= 0.0 && !matches!(spacing, LineSpacing::Exactly(_)) {
        lower(pl, &texts, v);
    }
    let tallest = texts.iter().map(|t| t.1).max_by(|a, b| a.height().total_cmp(&b.height()));
    let text_led = tallest.is_some_and(|t| t.height() > picture);
    let place = |t: Text| place_text(t, align, tallest, text_led);
    let exact = matches!(spacing, LineSpacing::Exactly(_));
    // Text that leads keeps its line, and the rest moves to where it is.
    let (line, at) = if picture > 0.0 && (align != TextAlignment::Center || !text_led || exact) {
        let all = texts.iter().map(|t| place(t.1)).chain([place_picture(picture, align)]);
        let (above, below) = all.fold((0.0f32, 0.0f32), |(a, b), p| (a.max(p.above), b.max(p.below)));
        let natural = above + below;
        let (height, at) = match (spacing, grid) {
            (LineSpacing::Exactly(h), _) => (h, h * 0.8),
            (LineSpacing::Multiple(m), Some(g)) => {
                let h = g.spaced(natural, m);
                (h, (h - natural) / 2.0 + above)
            }
            (LineSpacing::AtLeast(_), Some(g)) => {
                let h = g.snap_height(natural);
                (h, (h - natural) / 2.0 + above)
            }
            (LineSpacing::Multiple(m), None) => {
                let font = tallest.or_else(|| pl.styles.get(mark as usize).map(Text::of)).map_or(0.0, |t| t.height());
                (natural + (m - 1.0) * font, above)
            }
            (LineSpacing::AtLeast(h), None) => {
                let slack = (h - natural).max(0.0);
                (natural + slack, above + if align == TextAlignment::Bottom { 0.0 } else { slack })
            }
        };
        if !(height > 0.0 && height.is_finite() && at.is_finite()) {
            return;
        }
        (v.height, v.baseline, v.leading) = (height, top + at, (height - at - below).max(0.0));
        (v.text_asc, v.text_desc) = (above, below);
        (0.0, true)
    } else {
        let key = |t: &Text| if align == TextAlignment::Center { t.height() } else { t.asc };
        let Some(lead) = texts.iter().map(|t| t.1).max_by(|a, b| key(a).total_cmp(&key(b))) else { return };
        (place(lead).down, false)
    };
    for k in range.0..range.1 {
        let Some(c) = pl.clusters.get_mut(k) else { break };
        let down = match c.kind {
            ClKind::Object(_) if c.obj_h + c.obj_d > 0.0 => place_picture(c.obj_h + c.obj_d, align).down - line,
            ClKind::Text => match texts.iter().find(|t| t.0 == c.style) {
                Some(t) => place(t.1).down - line,
                None => continue,
            },
            _ => continue,
        };
        if down.abs() < 0.001 && !at {
            continue;
        }
        if matches!(c.kind, ClKind::Object(_)) {
            (c.obj_h, c.obj_d) = (c.obj_h - down, c.obj_d + down);
        } else {
            for g in pl.glyphs.get_mut(c.g0 as usize..c.g1 as usize).into_iter().flatten() {
                g.dy -= down;
            }
        }
    }
}

/// The letters of a line lined up at the top hang from it: text lowered by `w:position` sinks into
/// the gap above its letters, and one font unit, before the line grows (measured in Word).
fn lower(pl: &ParaLayout, texts: &[(u32, Text)], v: &mut Measure) {
    let mut grown = 0.0f32;
    for (k, t) in texts {
        let Some(st) = pl.styles.get(*k as usize) else { continue };
        let drop = (-st.rc.position).clamp(0.0, 1584.0);
        if drop > 0.0 {
            let unit = st.size / st.face.upem.max(1.0) as f32;
            grown = grown.max(t.height() + (drop - t.gap - unit).max(0.0));
        }
    }
    let single = v.text_asc + v.text_desc;
    if grown > single && grown.is_finite() {
        let more = grown - single;
        (v.height, v.baseline, v.text_asc) = (v.height + more, v.baseline + more, v.text_asc + more);
    }
}
