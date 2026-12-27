//! What words typed at a place of a page should look like: the text around it.

use crate::doc::{Doc, Page};
use crate::faces::{StandIn, stand_in};
use crate::fonts::Font;
use crate::letters::{Letters, letters};
use crate::object::Obj;
use std::collections::HashMap;

/// A way to write words.
#[derive(Clone, Debug, PartialEq)]
pub struct Type {
    /// The font of the file it is written with as far as that has the letters, by object number; 0 for none.
    pub font: u32,
    /// The family of this computer nearest to it, which writes the rest.
    pub family: String,
    pub bold: bool,
    pub italic: bool,
    pub size: f64,
    pub rgb: u32,
}

impl Default for Type {
    fn default() -> Self {
        Self { font: 0, family: "Helvetica".into(), bold: false, italic: false, size: 12.0, rgb: 0 }
    }
}

/// Letters in a row that look alike.
struct Run {
    font: usize,
    size: f64,
    rgb: u32,
    x0: f64,
    x1: f64,
    /// The baseline.
    y: f64,
    letters: usize,
    /// It ends as a label does: "Name:".
    label: bool,
    hidden: bool,
    /// It has letters of Devanagari.
    nepali: bool,
}

/// The families that show how a font looks, for a person who types with it: the nearest, and one for Nepali.
#[must_use]
pub fn family(font: &Font) -> String {
    crate::text::with_nepali(&nearest(font), "", font.face.kind())
}

fn nearest(font: &Font) -> String {
    match stand_in(font) {
        StandIn::Installed(name) => name,
        StandIn::Standard => font.face.standard().0.split('-').next().unwrap_or("Helvetica").to_owned(),
    }
}

fn runs(all: &Letters) -> Vec<Run> {
    let mut out: Vec<Run> = Vec::new();
    for l in &all.all {
        // Only what stands upright for the reader.
        if l.dx < 0.0 || l.dy.abs() > 0.01 * l.size + 0.001 || !(2.0..=400.0).contains(&l.size) {
            continue;
        }
        let says = all.says(l);
        let blank = says.trim().is_empty();
        let to = l.x + l.dx;
        if let Some(run) = out.last_mut()
            && run.font == l.font && (run.size - l.size).abs() < 0.05 && run.rgb == l.rgb && run.hidden == l.hidden
            && (run.y - l.y).abs() < 0.05 * l.size && l.x > run.x1 - l.size && l.x < run.x1 + 1.5 * l.size
        {
            if !blank {
                run.x1 = run.x1.max(to);
                run.letters += usize::from(!matches!(says, "_" | "." | "\u{2026}"));
                run.nepali |= says.chars().any(devanagari);
                run.label = says == ":" || (run.label && matches!(says, "_" | "." | "\u{2026}"));
            }
        } else if !blank {
            let letters = usize::from(!matches!(says, "_" | "." | "\u{2026}"));
            out.push(Run { font: l.font, size: l.size, rgb: l.rgb, x0: l.x, x1: to, y: l.y, letters, label: false, hidden: l.hidden, nepali: says.chars().any(devanagari) });
        }
    }
    out
}

fn devanagari(c: char) -> bool {
    matches!(c, '\u{900}'..='\u{97f}')
}

fn light(rgb: u32) -> f64 {
    let part = |s: u32, w: f64| f64::from(rgb >> s & 0xff) / 255.0 * w;
    part(16, 0.299) + part(8, 0.587) + part(0, 0.114)
}

/// What most of a page is written in.
#[must_use]
pub fn body(doc: &Doc, page: &Page) -> Type {
    let all = letters(doc, page);
    let runs = runs(&all);
    let Some(run) = common(&runs) else { return Type::default() };
    let used = &all.fonts[run.font];
    Type {
        font: if let Obj::Ref(id) = used.resource { id.0 } else { 0 },
        family: family(&used.font),
        bold: used.font.face.bold,
        italic: used.font.face.italic,
        size: run.size,
        rgb: run.rgb,
    }
}

fn common(runs: &[Run]) -> Option<&Run> {
    let mut count: HashMap<(usize, i64, u32), (usize, &Run)> = HashMap::new();
    for run in runs.iter().filter(|r| !r.hidden && r.letters > 0) {
        #[allow(clippy::cast_possible_truncation)]
        let held = count.entry((run.font, (run.size * 10.0).round() as i64, run.rgb)).or_insert((0, run));
        held.0 += run.letters;
    }
    count.values().max_by(|a, b| a.0.cmp(&b.0).then(b.1.y.total_cmp(&a.1.y))).map(|c| c.1)
}

/// How to write at (`x`, `y`) of a page as it shows, and the baseline of the line there, when there is one.
#[must_use]
pub fn near(doc: &Doc, page: &Page, x: f64, y: f64) -> (Type, Option<f64>) {
    let all = letters(doc, page);
    let runs = runs(&all);
    let shown = || runs.iter().filter(|r| !r.hidden && r.letters > 0);
    // What most of the page is written in.
    let common = common(&runs);

    // On the line itself: the baseline a press on the letters or the rule under them means.
    let on_line = runs
        .iter()
        .filter(|r| y > r.y - 1.0 * r.size && y < r.y + 0.35 * r.size)
        .map(|r| (r, (r.x0 - x).max(x - r.x1).max(0.0)))
        .filter(|(_, away)| *away < 260.0)
        // What stands before the words to type says more than what follows.
        .min_by(|a, b| (a.1 * if a.0.x0 > x { 2.0 } else { 1.0 }).total_cmp(&(b.1 * if b.0.x0 > x { 2.0 } else { 1.0 })));
    let baseline = on_line.map(|(r, _)| r.y);
    let line_run = on_line.and_then(|(r, _)| {
        // A rule of dots or dashes has the size of its line, and the words before it tell the rest.
        shown().filter(|o| (o.y - r.y).abs() < 0.3 * r.size).min_by(|a, b| {
            let away = |o: &Run| (o.x0 - x).max(x - o.x1).max(0.0) * if o.x0 > x { 2.0 } else { 1.0 };
            away(a).total_cmp(&away(b))
        })
    });
    let beside = || {
        shown()
            .map(|r| {
                let across = (r.x0 - x).max(x - r.x1).max(0.0);
                let down = if y > r.y { y - r.y } else { (r.y - 0.7 * r.size - y).max(0.0) };
                (r, down.hypot(across * 0.7) / r.size)
            })
            .filter(|(_, away)| *away < 4.0)
            .min_by(|a, b| a.1.total_cmp(&b.1))
            .map(|(r, _)| r)
            // A title is not what the words under it look like.
            .filter(|r| common.is_none_or(|c| r.size < 1.3 * c.size))
    };
    let Some(like) = line_run.or_else(beside).or(common) else {
        // A scan with words over it still tells a size.
        let hidden = runs.iter().filter(|r| r.hidden).min_by(|a, b| (a.y - y).abs().total_cmp(&(b.y - y).abs()));
        let size = hidden.map_or(12.0, |r| ((r.size * 2.0).round() / 2.0).clamp(6.0, 36.0));
        return (Type { size, ..Type::default() }, baseline);
    };

    let mut pick = like.font;
    let font = &all.fonts[pick].font;
    // "Name:" in bold asks for a name that is not.
    if font.face.bold && (like.label || common.is_some_and(|c| c.font != like.font && line_run.is_none())) {
        let regular = |f: &Font| !f.face.bold && !f.face.italic && f.face.kind() == font.face.kind();
        let same = shown().filter(|r| regular(&all.fonts[r.font].font));
        match same.max_by_key(|r| (all.fonts[r.font].font.face.family == font.face.family, r.letters)) {
            Some(r) => pick = r.font,
            None => {
                let mut plain = (**font).clone();
                plain.face.bold = false;
                let kind = Type { family: family(&plain), size: like.size, rgb: like.rgb, ..Type::default() };
                return (inked(kind, common), baseline);
            }
        }
    }
    let used = &all.fonts[pick];
    // A page with Nepali of its own says which font that is, for a line with both.
    let first = nearest(&used.font);
    let nepali = shown()
        .filter(|r| r.nepali && nearest(&all.fonts[r.font].font) != first)
        .max_by_key(|r| (all.fonts[r.font].font.face.bold == used.font.face.bold, r.letters));
    let kind = Type {
        font: if let Obj::Ref(id) = used.resource { id.0 } else { 0 },
        family: nepali.map_or_else(|| family(&used.font), |r| format!("{first},{}", nearest(&all.fonts[r.font].font))),
        bold: used.font.face.bold,
        italic: used.font.face.italic,
        size: (like.size * 100.0).round() / 100.0,
        rgb: like.rgb,
    };
    (inked(kind, common), baseline)
}

/// Small print in light gray is a hint, and what a person writes there is not.
fn inked(mut kind: Type, common: Option<&Run>) -> Type {
    const FAINT: f64 = 0.45;
    if light(kind.rgb) > FAINT {
        kind.rgb = common.map(|c| c.rgb).filter(|c| light(*c) <= FAINT).unwrap_or(0);
    }
    kind
}
