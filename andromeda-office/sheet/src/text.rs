//! The letters of a cell: shaped with the fonts the file names or what stands in for them, as wide as they are in
//! Excel, in lines. Everything here is in pixels of an unzoomed sheet, 96 to the inch.

use gridcraft_model::{Font, VertAlign};
use std::collections::HashMap;
use std::sync::{Arc, Mutex, OnceLock, PoisonError};
use wordcraft_fonts::{FaceRef, FontDb, word};

/// Pixels per point.
pub const PX: f32 = 96.0 / 72.0;
/// No cell draws more letters than this: Excel's own limit on a cell.
const MOST: usize = 32_767;

/// The part of a font that changes the letters' shapes and places.
#[derive(Clone, PartialEq, Eq, Hash, Debug)]
pub struct Face {
    name: String,
    /// Hundredths of a point.
    size: u32,
    bold: bool,
    italic: bool,
    raised: i8,
}

impl Face {
    #[must_use]
    pub fn of(font: &Font) -> Self {
        let raised = match font.vert {
            VertAlign::Baseline => 0,
            VertAlign::Superscript => 1,
            VertAlign::Subscript => -1,
        };
        Self { name: font.name.clone(), size: (font.size.clamp(1.0, 409.0) * 100.0).round() as u32, bold: font.bold, italic: font.italic, raised }
    }

    /// The size the letters are drawn at.
    fn px(&self) -> f32 {
        let full = self.full();
        if self.raised == 0 { full } else { full * 0.65 }
    }

    fn full(&self) -> f32 {
        self.size as f32 / 100.0 * PX
    }

    /// How far a line of this font reaches above and below its baseline.
    fn line(&self) -> (f32, f32) {
        static KNOWN: OnceLock<Mutex<HashMap<Face, (f32, f32)>>> = OnceLock::new();
        let known = KNOWN.get_or_init(Mutex::default);
        if let Some(v) = known.lock().unwrap_or_else(PoisonError::into_inner).get(self) {
            return *v;
        }
        let found = word::resolve(&self.name, self.bold, self.italic);
        let face = found.face.get();
        let (up, down) = wordcraft_fonts::office::office(&self.name, &face.family, self.bold, self.italic)
            .and_then(|o| o.line)
            .unwrap_or_else(|| {
                let (up, down) = face.vertical_metrics();
                (up / face.upem.max(1.0), down / face.upem.max(1.0))
            });
        let v = (up as f32 * self.full(), down.abs() as f32 * self.full());
        known.lock().unwrap_or_else(PoisonError::into_inner).insert(self.clone(), v);
        v
    }
}

/// Letters of one face and size, next to each other.
#[derive(Clone, Debug)]
pub struct Piece {
    /// Which of the runs asked for it is from.
    pub run: usize,
    pub face: FaceRef,
    pub size: f32,
    pub bold: bool,
    pub italic: bool,
    /// Glyph, and how far right and down of the piece's start it goes.
    pub glyphs: Vec<(u32, f32, f32)>,
    pub stretch: f32,
    pub x: f32,
    pub width: f32,
    /// How far above the line's baseline it stands.
    pub lift: f32,
    pub text: String,
    /// Where the spaces are, for lines set to both edges.
    spaces: usize,
}

#[derive(Clone, Debug, Default)]
pub struct Line {
    pub pieces: Vec<Piece>,
    pub width: f32,
    pub up: f32,
    pub down: f32,
    /// It ends where the text says, not where the cell does.
    pub ends: bool,
}

impl Line {
    #[must_use]
    pub fn height(&self) -> f32 {
        self.up + self.down
    }

    /// Opens the spaces until the line is `to` wide.
    fn spread(&mut self, to: f32) {
        let spaces: usize = self.pieces.iter().map(|p| p.spaces).sum();
        let more = to - self.width;
        if spaces == 0 || more <= 0.0 {
            return;
        }
        let each = more / spaces as f32;
        let mut moved = 0.0;
        for p in &mut self.pieces {
            p.x += moved;
            let mut inside = 0.0;
            // A glyph a byte at most: only text of one script is set this way in practice, the rest just stays tight.
            let plain = p.glyphs.len() == p.text.chars().count();
            if plain {
                for (g, c) in p.glyphs.iter_mut().zip(p.text.chars()) {
                    g.1 += inside;
                    if c == ' ' {
                        inside += each;
                    }
                }
            }
            p.width += inside;
            moved += inside;
        }
        self.width += moved;
    }
}

/// A cell's text in lines.
#[derive(Clone, Debug, Default)]
pub struct Block {
    pub lines: Vec<Line>,
    pub width: f32,
    pub height: f32,
}

/// A glyph with the byte it is for.
struct Shaped {
    at: usize,
    gid: u32,
    dx: f32,
    dy: f32,
    wide: f32,
}

struct Item {
    from: usize,
    to: usize,
    run: usize,
    rtl: bool,
    face: FaceRef,
    bold: bool,
    italic: bool,
    size: f32,
    stretch: f32,
    lift: f32,
    glyphs: Vec<Shaped>,
}

impl Item {
    fn width(&self, from: usize, to: usize) -> f32 {
        self.glyphs.iter().filter(|g| g.at >= from && g.at < to).map(|g| g.wide).sum()
    }

    fn piece(&self, text: &str, from: usize, to: usize, x: f32) -> Option<Piece> {
        let (from, to) = (from.max(self.from), to.min(self.to));
        if from >= to {
            return None;
        }
        let mut glyphs = Vec::new();
        let mut pen = 0.0;
        let mut put = |g: &Shaped, pen: &mut f32| {
            glyphs.push((g.gid, *pen + g.dx, -g.dy));
            *pen += g.wide;
        };
        let mine = |g: &&Shaped| g.at >= from && g.at < to;
        if self.rtl {
            // They come in reading order; the last is drawn first.
            let all: Vec<&Shaped> = self.glyphs.iter().filter(mine).collect();
            let mut end = all.len();
            while let Some(last) = end.checked_sub(1).and_then(|i| all.get(i)) {
                let start = all.iter().take(end).position(|g| g.at == last.at).unwrap_or(end - 1);
                for g in all.iter().take(end).skip(start) {
                    put(g, &mut pen);
                }
                end = start;
            }
        } else {
            for g in self.glyphs.iter().filter(mine) {
                put(g, &mut pen);
            }
        }
        let text = text.get(from..to).unwrap_or_default().to_owned();
        Some(Piece {
            run: self.run,
            face: self.face,
            size: self.size,
            bold: self.bold,
            italic: self.italic,
            glyphs,
            stretch: self.stretch,
            x,
            width: pen,
            lift: self.lift,
            spaces: text.matches(' ').count(),
            text,
        })
    }
}

fn is_mark(c: char) -> bool {
    matches!(c, '\u{200b}'..='\u{200f}' | '\u{fe00}'..='\u{fe0f}' | '\u{300}'..='\u{36f}' | '\u{2060}' | '\u{202a}'..='\u{202e}' | '\u{2066}'..='\u{2069}')
}

/// Splits a piece of one font and direction by the faces that have its letters, and shapes each.
fn items(text: &str, from: usize, to: usize, run: usize, font: &Face, rtl: bool, out: &mut Vec<Item>) {
    let db = FontDb::global();
    let found = word::resolve(&font.name, font.bold, font.italic);
    let primary = found.face.get();
    let office = wordcraft_fonts::office::office(&font.name, &primary.family, font.bold, font.italic);
    let Some(part) = text.get(from..to) else { return };
    let mut spans: Vec<(usize, usize, Option<FaceRef>)> = Vec::new();
    for (at, c) in part.char_indices() {
        let end = at + c.len_utf8();
        if let Some(last) = spans.last_mut() {
            let same = match last.2 {
                _ if c.is_whitespace() || c.is_control() || is_mark(c) => true,
                None => primary.covers(c),
                Some(f) => f.covers(c) && !(primary.covers(c) && !c.is_ascii_digit() && !c.is_ascii_punctuation()),
            };
            if same {
                last.1 = end;
                continue;
            }
        }
        let other = if primary.covers(c) || c.is_whitespace() || c.is_control() {
            None
        } else {
            let run: Vec<char> = part.get(at..).unwrap_or_default().chars().take_while(|c| !c.is_whitespace() && !primary.covers(*c)).take(64).collect();
            db.fallback_for_run(&run, primary.id(), font.bold, font.italic).map(|f| FaceRef::of(&f))
        };
        spans.push((at, end, other));
    }
    for (a, b, other) in spans {
        let face = other.unwrap_or(found.face);
        let stretch = if other.is_none() { office.map_or(1.0, |o| o.stretch(face.get())) } else { 1.0 };
        let px = font.px();
        let k = px / face.get().upem.max(1.0) as f32;
        let map = |c: char| if c == '\u{a0}' || c == '\t' { ' ' } else { c };
        let words = part.get(a..b).unwrap_or_default();
        // Excel joins no Latin letters and moves none closer together.
        static APART: OnceLock<Vec<wordcraft_fonts::Feature>> = OnceLock::new();
        let apart = APART.get_or_init(|| ["-liga", "-clig", "-kern"].iter().filter_map(|t| wordcraft_fonts::feature(t)).collect());
        let features: &[wordcraft_fonts::Feature] = if words.chars().all(|c| (c as u32) < 0x590) { apart } else { &[] };
        let shaped = wordcraft_fonts::shape_run(face.get(), words, features, map, rtl);
        let mut glyphs: Vec<Shaped> = shaped
            .iter()
            .map(|g| Shaped {
                at: from + a + g.cluster,
                gid: g.gid,
                dx: g.x_offset as f32 * k * stretch,
                dy: g.y_offset as f32 * k,
                wide: g.x_advance as f32 * k * stretch,
            })
            .collect();
        // As wide as Excel has it, letter by letter, where that is known.
        if let (Some(o), None) = (office, other) {
            let count = glyphs.len();
            for i in 0..count {
                let Some(at) = glyphs.get(i).map(|g| g.at) else { break };
                let next = glyphs.get(i + 1).map_or(from + b, |g| g.at);
                let alone = next > at && (i == 0 || glyphs.get(i - 1).is_some_and(|g| g.at < at));
                if let Some(w) = alone.then(|| text.get(at..next)).flatten().and_then(|t| o.width(t))
                    && let Some(g) = glyphs.get_mut(i)
                {
                    g.wide = w * px;
                }
            }
        }
        let asks_bold = font.bold && face.get().weight < 600.0;
        out.push(Item {
            from: from + a,
            to: from + b,
            run,
            rtl,
            face,
            bold: if other.is_none() { found.synth_bold } else { asks_bold },
            italic: if other.is_none() { found.synth_italic } else { font.italic && !face.get().italic },
            size: px,
            stretch,
            lift: match font.raised {
                1 => font.full() * 0.35,
                -1 => -font.full() * 0.1,
                _ => 0.0,
            },
            glyphs,
        });
    }
}

/// How lines are set.
#[derive(Clone, Copy, Debug, PartialEq, Default)]
pub struct Set {
    /// Lines end at this width.
    pub wrap: Option<f32>,
    /// Every line but the last of a paragraph reaches both edges.
    pub justify: bool,
    /// The last one too.
    pub spread: bool,
    /// The text reads from the right when it doesn't say itself.
    pub rtl: Option<bool>,
}

/// Sets text whose parts have fonts of their own.
#[must_use]
pub fn set(runs: &[(&str, Face)], how: Set) -> Block {
    let mut text = String::new();
    let mut ends = Vec::new();
    for (t, _) in runs {
        for c in t.chars().filter(|c| *c != '\r') {
            if text.len() > MOST * 4 {
                break;
            }
            text.push(c);
        }
        ends.push(text.len());
    }
    let mut block = Block::default();
    let mut at = 0;
    loop {
        let end = text.get(at..).and_then(|t| t.find('\n')).map_or(text.len(), |i| at + i);
        paragraph(&text, at, end, runs, &ends, how, &mut block);
        if end >= text.len() {
            break;
        }
        at = end + 1;
    }
    block.width = block.lines.iter().map(|l| l.width).fold(0.0, f32::max);
    block.height = block.lines.iter().map(Line::height).sum();
    block
}

fn paragraph(text: &str, from: usize, to: usize, runs: &[(&str, Face)], ends: &[usize], how: Set, block: &mut Block) {
    let run_at = |at: usize| ends.iter().position(|e| at < *e).unwrap_or(runs.len().saturating_sub(1));
    let Some((_, first)) = runs.get(run_at(from)) else { return };
    let part = text.get(from..to).unwrap_or_default();
    if part.is_empty() {
        let (up, down) = first.line();
        block.lines.push(Line { up, down, ends: true, ..Line::default() });
        return;
    }
    let plain = part.chars().all(|c| (c as u32) < 0x590 || ('\u{900}'..='\u{dff}').contains(&c));
    let level = how.rtl.map(|r| if r { unicode_bidi::Level::rtl() } else { unicode_bidi::Level::ltr() });
    let bidi = (!plain || how.rtl == Some(true)).then(|| unicode_bidi::ParagraphBidiInfo::new(part, level));
    let mut all: Vec<Item> = Vec::new();
    let mut at = from;
    while at < to {
        let run = run_at(at);
        let mut end = ends.get(run).copied().unwrap_or(to).min(to);
        let mut rtl = false;
        if let Some(b) = &bidi {
            let level = b.levels.get(at - from).copied();
            rtl = level.is_some_and(|l| l.is_rtl());
            let same = b.levels.iter().skip(at - from).take_while(|l| Some(**l) == level).count();
            end = end.min(at + same.max(1));
        }
        let Some((_, font)) = runs.get(run) else { break };
        items(text, at, end.max(at + 1), run, font, rtl, &mut all);
        at = end.max(at + 1);
    }
    let mut lines: Vec<(usize, usize)> = Vec::new();
    match how.wrap {
        None => lines.push((from, to)),
        Some(limit) => breaks(text, from, to, &all, limit.max(1.0), &mut lines),
    }
    let count = lines.len();
    for (i, (a, b)) in lines.into_iter().enumerate() {
        let last = i + 1 == count;
        // Spaces at the end of a line hang outside it.
        let shown = if how.wrap.is_some() { a + text.get(a..b).unwrap_or_default().trim_end_matches(' ').len() } else { b };
        let mut line = Line { ends: last, ..Line::default() };
        let mut order: Vec<&Item> = all.iter().filter(|i| i.from < shown.max(a + 1) && i.to > a).collect();
        if let Some(b) = &bidi {
            let levels: Vec<unicode_bidi::Level> = order.iter().filter_map(|i| b.levels.get(i.from.max(a) - from).copied()).collect();
            if levels.len() == order.len() {
                order = unicode_bidi::BidiInfo::reorder_visual(&levels).into_iter().filter_map(|i| order.get(i).copied()).collect();
            }
        }
        for item in order {
            let (up, down) = runs.get(item.run).map_or((0.0, 0.0), |r| r.1.line());
            line.up = line.up.max(up);
            line.down = line.down.max(down);
            if let Some(p) = item.piece(text, a, shown, line.width) {
                line.width += p.width;
                line.pieces.push(p);
            }
        }
        if line.up == 0.0 {
            (line.up, line.down) = first.line();
        }
        if let Some(limit) = how.wrap
            && (how.spread || how.justify && !last)
        {
            line.spread(limit);
        }
        block.lines.push(line);
    }
}

/// Where lines no wider than `limit` end.
fn breaks(text: &str, from: usize, to: usize, all: &[Item], limit: f32, out: &mut Vec<(usize, usize)>) {
    let part = text.get(from..to).unwrap_or_default();
    let mut wide = vec![0.0f32; part.len() + 1];
    for g in all.iter().flat_map(|i| &i.glyphs) {
        if let Some(w) = g.at.checked_sub(from).and_then(|i| wide.get_mut(i)) {
            *w += g.wide;
        }
    }
    // Where each letter starts, as if on one line.
    let mut pen = 0.0;
    for w in &mut wide {
        let mine = *w;
        *w = pen;
        pen += mine;
    }
    let place = |at: usize| wide.get(at).copied().unwrap_or(pen);
    let (mut start, mut good) = (0usize, None::<usize>);
    // Excel lets a hair more in than the cell is wide.
    let limit = limit + 0.01;
    for (at, _) in unicode_linebreak::linebreaks(part) {
        loop {
            let shown = start + part.get(start..at).unwrap_or_default().trim_end_matches(' ').len();
            if place(shown) - place(start) <= limit {
                good = Some(at);
                break;
            }
            if let Some(g) = good.filter(|g| *g > start) {
                out.push((from + start, from + g));
                start = g;
                good = None;
                continue;
            }
            // A word wider than the cell is cut where it has to be.
            let mut cut = None;
            for (i, _) in part.get(start..at).unwrap_or_default().char_indices().skip(1) {
                let here = start + i;
                if place(here) - place(start) > limit {
                    break;
                }
                // Not inside letters drawn as one.
                if all.iter().any(|x| x.glyphs.iter().any(|g| g.at == from + here)) {
                    cut = Some(here);
                }
            }
            let c = cut.unwrap_or_else(|| start + part.get(start..).and_then(|t| t.chars().next()).map_or(1, char::len_utf8));
            if c >= at {
                good = Some(at);
                break;
            }
            out.push((from + start, from + c));
            start = c;
        }
    }
    if start < part.len() || out.is_empty() {
        out.push((from + start, to));
    }
}

/// How wide a text of one font is on one line.
#[must_use]
pub fn width(font: &Font, text: &str) -> f32 {
    set(&[(text, Face::of(font))], Set::default()).width
}

/// The texts set last, so that scrolling doesn't set them again.
#[derive(Default)]
pub struct Kept {
    known: HashMap<Face, HashMap<String, Arc<Block>>>,
    count: usize,
}

impl Kept {
    /// A text of one font on one line for each of its own.
    pub fn plain(&mut self, text: &str, face: &Face, rtl: Option<bool>) -> Arc<Block> {
        if rtl.is_none()
            && let Some(b) = self.known.get(face).and_then(|m| m.get(text))
        {
            return b.clone();
        }
        let block = Arc::new(set(&[(text, face.clone())], Set { rtl, ..Set::default() }));
        if rtl.is_none() && text.len() < 256 {
            if self.count > 40_000 {
                self.known.clear();
                self.count = 0;
            }
            self.count += 1;
            self.known.entry(face.clone()).or_default().insert(text.to_owned(), block.clone());
        }
        block
    }
}
