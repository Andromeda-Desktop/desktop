//! Andromeda's own: the formulas in a slide's text, set by the same code as the Word engine's.
//!
//! A formula takes as many places in the paragraph as it has letters in the file (carets and edits count those), and
//! breaks across lines only before an operator, as PowerPoint breaks it.

use std::collections::HashMap;
use std::sync::{Arc, Mutex, OnceLock, PoisonError};

use wordcraft_doc::math::{MClass, MNode, MRun, Math, MathJc, MathProps, math_class};
use wordcraft_doc::math_edit::each_run_mut;
use wordcraft_doc::resolve::ResolvedChar;
use wordcraft_doc::{Rgb, TextColor};
use wordcraft_layout::math::{MItem, MathLayout, layout_equation};

use super::run::{Deco, DecoLine};
use super::style::{Cell, ParaShaped, Style};
use super::{Align, FontDb, GlyphRun, Rect, Rgba};

/// A formula as it stands in the file.
pub(crate) struct Formula {
    math: Math,
    /// On a line of its own.
    display: bool,
    pub(crate) size: Option<f64>,
}

/// One unbroken piece of a formula, hung on its first cell.
pub(crate) struct Piece {
    pub(crate) cell: usize,
    pub(crate) cells: usize,
    pub(crate) ascent: f64,
    pub(crate) descent: f64,
    items: Vec<MItem>,
    /// Where the piece starts in the formula.
    from: f64,
}

const KEPT: usize = 1024;

/// Reads a formula, once.
pub(crate) fn read(omml: &str) -> Option<Arc<Formula>> {
    type Known = HashMap<String, Option<Arc<Formula>>>;
    static KNOWN: OnceLock<Mutex<Known>> = OnceLock::new();
    let known = KNOWN.get_or_init(Mutex::default);
    if let Some(f) = known.lock().unwrap_or_else(PoisonError::into_inner).get(omml) {
        return f.clone();
    }
    let made = craft_math::omml::read_str(omml).filter(|m| !m.is_empty());
    // The reader and the Word engine's layout each have the same tree as a type of their own.
    let made = made.and_then(|m| serde_json::from_value::<Math>(serde_json::to_value(m).ok()?).ok()).map(|mut math| {
        let mut size = None;
        each_run_mut(&mut math.nodes, &mut |r| {
            size = size.or(r.size.map(f64::from));
        });
        Arc::new(Formula { display: omml.trim_start().starts_with("<m:oMathPara"), math, size })
    });
    let mut known = known.lock().unwrap_or_else(PoisonError::into_inner);
    if known.len() >= KEPT {
        known.clear();
    }
    known.insert(omml.to_owned(), made.clone());
    made
}

impl Formula {
    /// Where a formula on a line of its own goes.
    pub(crate) fn align(&self) -> Option<Align> {
        self.display.then_some(match self.math.jc {
            MathJc::Left => Align::Left,
            MathJc::Right => Align::Right,
            _ => Align::Center,
        })
    }
}

fn plain() -> &'static ResolvedChar {
    static PLAIN: OnceLock<ResolvedChar> = OnceLock::new();
    PLAIN.get_or_init(|| wordcraft_doc::styles::StyleSheet::default().resolve_char(None, &Default::default()))
}

fn rgb(c: Rgba) -> Rgb {
    Rgb(c.r, c.g, c.b)
}

/// Sets the formula in cells `at .. at + n`, whose shaped letters it replaces.
pub(crate) fn place(f: &Formula, st: &Style, scale: f64, avail: f64, cells: &mut [Cell], (at, n): (usize, usize)) -> Vec<Piece> {
    let mut math = f.math.clone();
    each_run_mut(&mut math.nodes, &mut |r| {
        if let Some(s) = r.size.as_mut().filter(|_| scale < 1.0) {
            *s = (f64::from(*s) * scale).round().max(1.0) as f32;
        }
    });
    let mut rc = plain().clone();
    (rc.size, rc.font) = (st.size as f32, st.face.family.clone());
    rc.color = TextColor::Rgb(rgb(st.color));
    let set = layout_equation(&math, "", &rc, f.display, avail as f32, &MathProps::default(), &mut 0);
    let cuts = if f.display { Vec::new() } else { cuts(&math.nodes, &set, n) };
    for c in cells.get_mut(at..at + n).into_iter().flatten() {
        (c.ch, c.head, c.adv, c.boundary) = ('\u{fffc}', at, 0.0, false);
        c.glyphs.clear();
    }
    let mut items = set.items;
    let mut pieces = Vec::new();
    for i in 0..=cuts.len() {
        let (c0, x0) = if i == 0 { (0, 0.0) } else { cuts.get(i - 1).copied().unwrap_or((0, 0.0)) };
        let (c1, x1) = cuts.get(i).copied().unwrap_or((n, f64::from(set.width)));
        let last = i == cuts.len();
        let (mine, rest): (Vec<_>, Vec<_>) = items.into_iter().partition(|it| last || left(it) < x1 - 0.01);
        items = rest;
        for c in cells.get_mut(at + c0..at + c1).into_iter().flatten() {
            c.head = at + c0;
        }
        if let Some(c) = cells.get_mut(at + c0) {
            (c.adv, c.boundary) = ((x1 - x0).max(0.0), true);
        }
        pieces.push(Piece { cell: at + c0, cells: c1 - c0, ascent: f64::from(set.ascent), descent: f64::from(set.descent), items: mine, from: x0 });
    }
    pieces
}

fn left(it: &MItem) -> f64 {
    match it {
        MItem::Glyphs { glyphs, .. } => glyphs.iter().map(|g| f64::from(g.1)).fold(f64::INFINITY, f64::min),
        MItem::Rect { x, .. } => f64::from(*x),
        MItem::Line { x0, x1, .. } => f64::from(x0.min(*x1)),
        MItem::ScreenOnly(i) => left(i),
    }
}

/// Where the formula may go on on the next line: before which of its letters, and how far along.
fn cuts(nodes: &[MNode], set: &MathLayout, n: usize) -> Vec<(usize, f64)> {
    let (mut out, mut letters, mut units) = (Vec::new(), 0, 0);
    let mut cut = |letters: usize, units: usize| {
        let slot = set.slots.iter().find(|s| s.path.is_empty() && s.off == units);
        if let Some(s) = slot.filter(|_| letters > 0 && letters < n) {
            out.push((letters, f64::from(s.x)));
        }
    };
    for node in nodes {
        if let MNode::Run(MRun { text, nor, .. }) = node {
            for c in text.chars() {
                if !nor && matches!(math_class(c), MClass::Rel | MClass::Bin) {
                    cut(letters, units);
                }
                letters += 1;
                units += 1;
            }
        } else {
            let mut one = vec![node.clone()];
            each_run_mut(&mut one, &mut |r| letters += r.text.chars().count());
            units += 1;
        }
    }
    out.dedup_by(|b, a| b.0 <= a.0 || b.1 <= a.1);
    out
}

/// Draws the piece whose first cell stands at `x`.
pub(crate) fn emit(p: &ParaShaped, piece: &Piece, st: &Style, para: usize, x: f64, baseline: f64, runs: &mut Vec<GlyphRun>, decos: &mut Vec<Deco>) {
    let dx = x - piece.from;
    let own = rgb(st.color);
    let paint = |c: Rgb| if c == own { st.color } else { Rgba { r: c.0, g: c.1, b: c.2, a: st.color.a } };
    let flat = |rect: Rect, color: Rgba| Deco { rect, color, behind: false, para, line: DecoLine::Solid };
    debug_assert!(piece.cell + piece.cells <= p.cells.len());
    for item in &piece.items {
        match item {
            MItem::Glyphs { face, size, color, synth_bold, synth_italic, glyphs, text, ranges } => runs.push(GlyphRun {
                face: FontDb::global().of(*face),
                size: f64::from(*size),
                color: paint(*color),
                cells: (0..glyphs.len())
                    .map(|i| (piece.cell, ranges.get(i).and_then(|r| text.get(r.clone())).and_then(|t| t.chars().next()).unwrap_or('\u{fffc}')))
                    .collect(),
                glyphs: glyphs.iter().map(|(g, x, y)| (*g, dx + f64::from(*x), baseline - f64::from(*y))).collect(),
                fake_bold: *synth_bold,
                fake_italic: *synth_italic,
                outline: None,
                para,
                chars: (piece.cell, piece.cell + piece.cells),
                link: st.link,
                alpha: st.alpha,
                gradient: None,
                effects: st.effects,
                upright: false,
                formula: true,
            }),
            MItem::Rect { x, y, w, h, color } => {
                let (x, y, w, h) = (f64::from(*x), f64::from(*y), f64::from(*w), f64::from(*h));
                decos.push(flat(Rect::new(dx + x, baseline - y - h, dx + x + w, baseline - y), paint(*color)));
            }
            MItem::Line { x0, y0, x1, y1, width, color, .. } => {
                // A slanting line in short steps: text has boxes only.
                let (a, b) = ((dx + f64::from(*x0), baseline - f64::from(*y0)), (dx + f64::from(*x1), baseline - f64::from(*y1)));
                let (w, h, thick) = (b.0 - a.0, b.1 - a.1, f64::from(*width).max(0.25));
                let steps = if h.abs() < 0.01 || w.abs() < 0.01 { 1 } else { ((w.abs().min(h.abs()) / (thick * 0.5)).ceil() as usize).clamp(1, 200) };
                for i in 0..steps {
                    let at = |k: usize| (a.0 + w * k as f64 / steps as f64, a.1 + h * k as f64 / steps as f64);
                    let (p, q) = (at(i), at(i + 1));
                    let r = Rect::new(p.0.min(q.0), p.1.min(q.1), p.0.max(q.0), p.1.max(q.1));
                    let (gx, gy) = ((thick - r.width()).max(0.0) / 2.0, if w.abs() < 0.01 { 0.0 } else { (thick - r.height()).max(0.0) / 2.0 });
                    decos.push(flat(Rect::new(r.x0 - gx, r.y0 - gy, r.x1 + gx, r.y1 + gy), paint(*color)));
                }
            }
            MItem::ScreenOnly(_) => {}
        }
    }
}
