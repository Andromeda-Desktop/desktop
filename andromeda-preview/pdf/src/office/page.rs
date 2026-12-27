//! What a page is made of, in the order it is read: bands of columns, and in them paragraphs, rows, tables and pictures.
//! Places are in points from the top left of the page as it shows, y down.

use crate::doc::{Doc, Page};
use crate::edit::layout::{Align, Block, Kind, Layout, Letter, Line, Word, ended, hyphen, right_to_left, syllabic, unturned};
use crate::edit::pictures::pictures;
use crate::edit::trace::Trace;
use crate::object::{Id, Obj};
use crate::signs;
use crate::office::heads::Heads;
use crate::office::face::{Named, named};
use crate::office::table::Turn;
use crate::office::{shape, table};
use std::collections::{HashMap, HashSet};

/// x0, y0, x1, y1, y down.
pub type Area = [f64; 4];

/// How letters look.
#[derive(Clone, Debug, Default, PartialEq)]
#[allow(clippy::struct_excessive_bools)]
pub struct Look {
    pub family: String,
    /// Which of [`Sheet::faces`] that is.
    pub face: usize,
    /// The font for Nepali and Hindi, where the letters are.
    pub nepali: &'static str,
    /// Space between letters, in points.
    pub apart: f64,
    pub bold: bool,
    pub italic: bool,
    pub under: bool,
    pub struck: bool,
    pub size: f64,
    pub rgb: u32,
    /// Above the line or below it.
    pub raised: i8,
    /// The colour behind the words.
    pub behind: Option<u32>,
    pub link: Option<String>,
}

impl Look {
    /// The font for its Nepali and Hindi.
    #[must_use]
    pub const fn nepali_or(&self) -> &'static str {
        if self.nepali.is_empty() { shape::SANS } else { self.nepali }
    }
}

/// `text` holds '\u{ad}' where a word may be parted at a line's end, a tab between parts of a row, and '\n' where a
/// person ended a line.
#[derive(Clone, Debug, PartialEq)]
pub struct Run {
    pub text: String,
    pub look: Look,
}

/// Where a tab goes to.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct Stop {
    pub at: f64,
    /// What follows ends there, and does not start.
    pub ends: bool,
    /// Dots lead to it.
    pub dots: bool,
}

/// Which letter a word begins with, and from where to where it goes.
pub type Spot = (usize, f64, f64);

/// Lines that are written as one.
#[derive(Clone, Debug)]
pub struct Para {
    pub runs: Vec<Run>,
    pub align: Align,
    /// The room its lines have, and where the first one starts.
    pub x0: f64,
    pub x1: f64,
    pub first: f64,
    /// Each line's start, end and baseline.
    pub lines: Vec<(f64, f64, f64)>,
    /// The next word of some line would have fitted if its room had ended here.
    pub tight: f64,
    /// Which letter of its text begins each line but the first.
    pub breaks: Vec<usize>,
    /// Its words: which letter each begins with, and from where to where it goes.
    pub spots: Vec<Spot>,
    /// From one baseline to the next.
    pub lead: f64,
    pub size: f64,
    /// Its bullet or number, and where that starts.
    pub sign: Option<(Vec<Run>, f64)>,
    /// It reads from right to left.
    pub back: bool,
    /// Tab stops of a row.
    pub stops: Vec<Stop>,
    /// How deep a heading it is, from 1; 0 for none.
    pub heading: u8,
}

impl Para {
    #[must_use]
    pub fn area(&self) -> Area {
        let x0 = self.lines.iter().map(|l| l.0).fold(f64::MAX, f64::min);
        let x1 = self.lines.iter().map(|l| l.1).fold(f64::MIN, f64::max);
        let x0 = self.sign.as_ref().map_or(x0, |s| s.1.min(x0));
        let (top, bottom) = (self.lines.first().map_or(0.0, |l| l.2), self.lines.last().map_or(0.0, |l| l.2));
        [x0, top - 0.8 * self.size, x1, bottom + 0.22 * self.size]
    }

    #[must_use]
    pub fn text(&self) -> String {
        self.runs.iter().map(|r| r.text.as_str()).collect()
    }
}

/// One after the other in a column or cell.
#[derive(Clone, Debug)]
pub enum Piece {
    Para(Para),
    Table(table::Table),
    /// One of [`Sheet::pictures`], in the flow of the text.
    Picture(usize),
}

impl Piece {
    #[must_use]
    pub fn area(&self, sheet: &[Shown]) -> Area {
        match self {
            Self::Para(p) => p.area(),
            Self::Table(t) => t.area(),
            Self::Picture(i) => sheet[*i].area,
        }
    }
}

pub struct Column {
    pub x0: f64,
    pub x1: f64,
    pub pieces: Vec<Piece>,
}

pub struct Band {
    pub y0: f64,
    pub y1: f64,
    pub columns: Vec<Column>,
}

/// Something that is painted from the page.
#[derive(Clone, Debug)]
pub struct Shown {
    pub area: Area,
    /// The one picture of the file that it is, when it is one and nothing cuts or turns it.
    pub source: Option<Id>,
    /// It is the ground that the page is written on.
    pub ground: bool,
}

/// A line or a coloured box that stays where it is.
#[derive(Clone, Debug)]
pub struct Mark {
    pub area: Area,
    pub fill: Option<u32>,
    /// Its line: how wide, and its colour.
    pub line: Option<(f64, u32)>,
    pub round: bool,
}

pub struct Sheet {
    pub size: (f64, f64),
    pub bands: Vec<Band>,
    pub marks: Vec<Mark>,
    pub pictures: Vec<Shown>,
    /// Which of the pictures no text has room for: they lie behind it.
    pub loose: Vec<usize>,
    /// Letters of the page that went into the text: what is painted has to do without them.
    pub taken: HashSet<usize>,
    /// What stands at its top and foot as on the pages around it.
    pub head: Edge,
    pub foot: Edge,
    /// Places a person should look at.
    pub doubts: Vec<Doubt>,
    /// The fonts to name.
    pub faces: Vec<Named>,
    /// The number that its head or foot tells, and whether in Nepali digits.
    pub number: Option<(i64, bool)>,
    /// How many letters the page has, in the text or not.
    pub letters: usize,
}

/// A page's head or foot.
#[derive(Clone, Debug, Default)]
pub struct Edge {
    pub pieces: Vec<Piece>,
    pub marks: Vec<Mark>,
    /// Which of [`Sheet::pictures`].
    pub pictures: Vec<usize>,
}

impl Edge {
    #[must_use]
    pub fn is_empty(&self) -> bool {
        self.pieces.is_empty() && self.marks.is_empty() && self.pictures.is_empty()
    }
}

/// Why a place may not be as it was.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Why {
    /// The page is a picture, and nobody has read its words.
    Scan,
    /// Letters that the file does not say what they are.
    Letters,
    /// A table without lines, whose columns had to be guessed.
    Columns,
    /// Figures that can be read in two ways.
    Figures,
    /// Letters that nobody can read and that no picture stands for.
    Lost,
}

#[derive(Clone, Copy, Debug)]
pub struct Doubt {
    pub why: Why,
    pub area: Area,
}

pub fn cross(a: &Area, b: &Area) -> bool {
    a[0] < b[2] && b[0] < a[2] && a[1] < b[3] && b[1] < a[3]
}

pub fn joined(a: Area, b: Area) -> Area {
    [a[0].min(b[0]), a[1].min(b[1]), a[2].max(b[2]), a[3].max(b[3])]
}

/// How much of `inner` is in `outer`.
pub fn within(inner: &Area, outer: &Area) -> f64 {
    let (w, h) = (inner[2].min(outer[2]) - inner[0].max(outer[0]), inner[3].min(outer[3]) - inner[1].max(outer[1]));
    let all = ((inner[2] - inner[0]) * (inner[3] - inner[1])).max(1e-6);
    (w.max(0.0) * h.max(0.0) / all).min(1.0)
}

/// A straight line of the page, along it from `from` to `to`.
#[derive(Clone, Copy, Debug)]
pub struct Rule {
    pub from: f64,
    pub to: f64,
    pub at: f64,
    pub wide: f64,
    pub rgb: u32,
    /// It is the edge of a coloured box and no line of its own.
    pub edge: bool,
    /// Which of the shapes.
    pub shape: usize,
}

/// The straight lines and boxes of a page.
#[derive(Default)]
pub struct Rules {
    pub flat: Vec<Rule>,
    pub upright: Vec<Rule>,
    /// Coloured boxes: area, colour and which shape.
    pub fills: Vec<(Area, u32, usize)>,
}

/// From here on letters lean on purpose, for each em up.
const LEANS: f64 = 0.1;
/// Thinner than this a box is a line.
const THIN: f64 = 2.6;
/// And a long one that is no wider than this.
const THICK: f64 = 4.5;

#[derive(Default)]
struct Near {
    flat: Vec<Rule>,
    fills: Vec<(Area, u32, usize)>,
}

struct Reader<'a> {
    doc: &'a Doc,
    page: Page,
    layout: Layout,
    size: (f64, f64),
    rules: Rules,
    fonts: HashMap<usize, Named>,
    /// The space between letters, in ems, that makes words of a font as long as they are, by the font and how the page
    /// spaces it.
    apart: HashMap<(usize, i64), f64>,
    /// How large the font for Nepali and Hindi has to be to take the room that a font of the file does.
    sizes: HashMap<usize, f64>,
    /// The same for the Latin letters of fonts for Nepali and Hindi.
    latin: HashMap<usize, f64>,
    links: Vec<(Area, String)>,
    /// Shapes that are drawn by a table, a paragraph or a picture.
    used: HashSet<usize>,
    taken: HashSet<usize>,
    /// Where signs stand that nobody knows: they are painted.
    odd: Vec<Area>,
    /// The way that the words run which are read right now.
    frame: Turn,
}

impl Reader<'_> {
    fn shown(&self, a: Area) -> Area {
        self.page.rect_to_shown(a)
    }

    fn rules(&self) -> Rules {
        let mut out = Rules::default();
        let whole = self.size;
        for (i, s) in self.layout.trace.shapes.iter().enumerate() {
            if (s.curved || s.slanted) && !s.round {
                continue;
            }
            let clip = self.shown(s.clip);
            for part in &s.parts {
                let p = self.shown(*part);
                let p = [p[0].max(clip[0]), p[1].max(clip[1]), p[2].min(clip[2]), p[3].min(clip[3])];
                let (w, h) = (p[2] - p[0], p[3] - p[1]);
                if w < 0.0 || h < 0.0 || w > 0.97 * whole.0 && h > 0.97 * whole.1 {
                    continue;
                }
                let rgb = s.fill.filter(|_| s.stroke.is_none()).or(s.stroke).or(s.fill).unwrap_or(0);
                let rule = |from, to, at, wide: f64, edge| Rule { from, to, at, wide: wide.max(0.25), rgb, edge, shape: i };
                if h <= THIN && w > 6.0 || h <= THICK && w > 6.0 * h {
                    out.flat.push(rule(p[0], p[2], f64::midpoint(p[1], p[3]), h, false));
                } else if w <= THIN && h > 4.0 || w <= THICK && h > 6.0 * w {
                    out.upright.push(rule(p[1], p[3], f64::midpoint(p[0], p[2]), w, false));
                } else if w > 6.0 && h > 4.0 {
                    // The box of a line that is drawn around takes in half its pen on each side.
                    let pen = if s.stroke.is_some() { 0.75 } else { 0.0 };
                    let edge = s.stroke.is_none();
                    // A band from one end of the page to the other is no cell, and where the page ends is no line.
                    let ends = |at: f64, end: f64| at < 0.5 || at > end - 0.5;
                    if !(ends(p[0], whole.0) && ends(p[2], whole.0)) {
                        out.flat.extend([p[1] + pen / 2.0, p[3] - pen / 2.0].into_iter().filter(|y| !ends(*y, whole.1)).map(|y| rule(p[0], p[2], y, pen, edge)));
                        out.upright.extend([p[0] + pen / 2.0, p[2] - pen / 2.0].into_iter().filter(|x| !ends(*x, whole.0)).map(|x| rule(p[1], p[3], x, pen, edge)));
                    }
                    if let Some(fill) = s.fill {
                        out.fills.push((p, fill, i));
                    }
                }
            }
        }
        out
    }

    /// Web and mail addresses that places of the page lead to; "#3:40" is a place 40 points down the fourth page.
    fn links(&self) -> Vec<(Area, String)> {
        let object = self.doc.get(self.page.id);
        let Some(dict) = object.dict() else { return Vec::new() };
        let mut out = Vec::new();
        for mark in self.doc.at(dict, "Annots").array().unwrap_or_default() {
            let mark = self.doc.resolve(mark);
            let Some(mark) = mark.dict().filter(|m| m.is("Subtype", "Link")) else { continue };
            let action = self.doc.dict_at(mark, "A");
            let inside = || {
                let (id, y) = crate::pages::place(self.doc, mark)?;
                let pages = self.doc.pages();
                let n = pages.iter().position(|p| p.id == id)?;
                let y = y.map_or(0.0, |y| pages[n].to_shown(0.0, y).1.clamp(0.0, pages[n].size().1));
                Some(format!("#{n}:{y:.0}").into_bytes())
            };
            let to = match self.doc.at(&action, "URI") {
                Obj::Str(to) => to,
                _ => match inside() { Some(to) => to, None => continue },
            };
            let to = String::from_utf8_lossy(&to).into_owned();
            let r = self.doc.numbers_at(mark, "Rect");
            if let [x0, y0, x1, y1] = r[..]
                && ["http://", "https://", "mailto:", "#"].iter().any(|s| to.starts_with(s))
                && !to.contains(char::is_control)
            {
                out.push((self.shown([x0.min(x1), y0.min(y1), x0.max(x1), y0.max(y1)]), to));
            }
        }
        out
    }

    /// Whether a block's lines run from left to right for the reader.
    fn level(&self, block: &Block) -> bool {
        let a = self.page.to_shown(0.0, 0.0);
        let (x, y) = unturned(block.turn, 1.0, 0.0);
        let b = self.page.to_shown(x, y);
        (b.0 - a.0 - 1.0).abs() < 0.01 && (b.1 - a.1).abs() < 0.01
    }

    /// Which way its words run, when that is up or down.
    fn turn(&self, block: &Block) -> Turn {
        let a = self.page.to_shown(0.0, 0.0);
        let (x, y) = unturned(block.turn, 1.0, 0.0);
        let b = self.page.to_shown(x, y);
        match b.1 - a.1 {
            _ if (b.0 - a.0).abs() > 0.01 => Turn::None,
            d if d < 0.0 => Turn::Up,
            _ => Turn::Down,
        }
    }

    fn point(&self, block: &Block, x: f64, y: f64) -> (f64, f64) {
        let (x, y) = block.place(x, y);
        self.frame.point(self.page.to_shown(x, y))
    }

    fn face(&mut self, font: usize) -> Named {
        let used = &self.layout.trace.fonts[font];
        self.fonts.entry(font).or_insert_with(|| named(&used.font)).clone()
    }

    /// What letters that are spaced alike share.
    fn spacing(&self, letter: &Letter) -> (usize, i64) {
        let t = &self.layout.trace;
        let glyph = &t.glyphs[letter.glyphs[0]];
        let show = &t.shows[glyph.show];
        #[allow(clippy::cast_possible_truncation)]
        let own = if show.size == 0.0 { 0 } else { (show.letter / show.size.abs() * 50.0).round() as i64 };
        (glyph.font, own)
    }

    /// Compares the length of words with the one they have in the font that is named for theirs.
    fn measure(&mut self, blocks: &[Block]) {
        let mut sums: HashMap<(usize, i64), (f64, f64)> = HashMap::new();
        // Dots that lead to a number are not spaced as words are.
        let dot = |l: &Letter| l.text == "." || l.text == "\u{b7}";
        let mut joined: HashMap<usize, (f64, f64)> = HashMap::new();
        let mut latin: HashMap<usize, (f64, f64)> = HashMap::new();
        for line in blocks.iter().flat_map(|b| &b.lines) {
            for word in &line.words {
                let text = word.text();
                if text.chars().count() > 1 && text.chars().all(nepali) {
                    let (first, size) = (&word.letters[0], word.letters[0].size);
                    let glyph = &self.layout.trace.glyphs[first.glyphs[0]];
                    let bold = self.layout.trace.fonts[glyph.font].font.face.bold || self.layout.trace.shows[glyph.show].thick();
                    let sum = joined.entry(glyph.font).or_default();
                    *sum = (sum.0 + (word.x1() - word.x0()) / size.max(0.1), sum.1 + shape::wide(&text, self.nepali(glyph.font), bold));
                    continue;
                }
                for part in word.letters.chunk_by(|a, b| self.spacing(a) == self.spacing(b) && dot(a) == dot(b) && (a.size - b.size).abs() < 0.01 * a.size && (a.y - b.y).abs() < 0.01 * a.size).map(<[Letter]>::to_vec).collect::<Vec<_>>() {
                    let key = self.spacing(&part[0]);
                    let face = self.face(key.0);
                    let all: Vec<char> = part.iter().flat_map(|l| l.text.chars()).collect();
                    let Some(usual) = all.iter().map(|c| face.width(*c)).sum::<Option<f64>>() else { continue };
                    if all.len() < 2 || part[0].size <= 0.0 || !all.iter().any(|c| c.is_alphanumeric()) {
                        continue;
                    }
                    let long = (part.iter().map(|l| l.x1).fold(f64::MIN, f64::max) - part[0].x0) / part[0].size;
                    if face.small {
                        let sum = latin.entry(key.0).or_default();
                        *sum = (sum.0 + long, sum.1 + usual);
                        continue;
                    }
                    let sum = sums.entry(key).or_default();
                    #[allow(clippy::cast_precision_loss)]
                    let gaps = (all.len() - 1) as f64;
                    *sum = (sum.0 + long - usual, sum.1 + gaps);
                }
            }
        }
        self.sizes = joined.into_iter().filter(|(_, (_, new))| *new > 0.0).map(|(k, (was, new))| (k, (was / new).clamp(0.5, 1.2))).collect();
        // The Latin letters of such fonts are small for their size.
        self.latin = latin.into_iter().filter(|(_, (_, new))| *new > 0.0).map(|(k, (was, new))| (k, (was / new).clamp(0.5, 1.2))).filter(|(_, r)| (r - 1.0).abs() > 0.04).collect();
        self.apart = sums.into_iter().map(|(k, (over, gaps))| (k, (over / gaps).clamp(-0.08, 0.6))).filter(|(_, v)| v.abs() > 0.002).collect();
    }

    /// The font that Nepali and Hindi of a font of the file will be in: with thick and thin strokes, or even ones.
    fn nepali(&self, font: usize) -> &'static str {
        let name = self.layout.trace.fonts[font].font.face.family.to_lowercase();
        let old = self.layout.old.get(font).is_some_and(Option::is_some);
        if old || ["kokila", "utsaah", "aparajita", "sanskrit", "serif"].iter().any(|n| name.contains(n)) { shape::SERIF } else { shape::SANS }
    }

    /// Its edge was drawn too, in its own colour: bold by hand.
    fn traced(&self, letter: &Letter) -> bool {
        let shows = || letter.glyphs.iter().map(|&g| &self.layout.trace.shows[self.layout.trace.glyphs[g].show]);
        shows().any(|s| s.mode == 1 && s.stroke == s.ink.rgb) && shows().any(|s| s.mode == 0)
    }

    /// How a letter looks in a line of letters of `size` on `base`.
    fn look(&mut self, block: &Block, letter: &Letter, size: f64, base: f64, near: &Near) -> Look {
        let glyph = self.layout.trace.glyphs[letter.glyphs[0]].clone();
        let shown = &self.layout.trace.shows[glyph.show];
        let own = &self.layout.trace.fonts[glyph.font].font.face;
        let old = self.layout.old.get(glyph.font).is_some_and(Option::is_some);
        // The old Nepali fonts often call themselves leaning, and are not.
        let (rgb, bold, italic) = (shown.ink.rgb, own.bold || shown.thick() || self.traced(letter) || old && heavy(&own.family), own.italic && !old || glyph.lean() > LEANS);
        let face = self.face(glyph.font);
        let apart = self.apart.get(&self.spacing(letter)).copied().unwrap_or(0.0);
        let small = letter.size < 0.86 * size;
        let raised = if small && letter.y - base > 0.08 * size {
            1
        } else if small && base - letter.y > 0.05 * size {
            -1
        } else {
            0
        };
        let (x0, y) = self.point(block, letter.x0, letter.y);
        let (x1, _) = self.point(block, letter.x1, letter.y);
        let mid = f64::midpoint(x0, x1);
        let (mut under, mut struck) = (false, false);
        for r in &near.flat {
            if r.wide > 0.16 * size || mid < r.from - 0.5 || mid > r.to + 0.5 {
                continue;
            }
            let down = r.at - y;
            if (-0.02 * size..0.3 * size).contains(&down) && self.under(block, r) {
                under = true;
            } else if (0.18 * size..0.42 * size).contains(&-down) && self.under(block, r) {
                struck = true;
            }
        }
        let place = [x0, y - 0.6 * letter.size, x1, y];
        let behind = near.fills.iter().rev().find(|(a, _, _)| {
            let high = a[3] - a[1];
            high < 2.2 * size && mid > a[0] && mid < a[2] && a[1] < place[1] && a[3] > y - 0.1 * size && a[2] - a[0] < 0.9 * self.size.0
        });
        let behind = behind.filter(|(a, f_rgb, _)| *f_rgb != 0xff_ffff && *f_rgb != rgb && self.marks_words(block, a)).map(|f| (f.1, f.2));
        if let Some((_, shape)) = behind {
            self.used.insert(shape);
        }
        let other = letter.text.chars().any(|c| c.is_alphanumeric() && !nepali(c));
        let grown = if other { &self.latin } else { &self.sizes }.get(&glyph.font).copied().unwrap_or(1.0);
        let link = self.links.iter().find(|(a, _)| mid > a[0] && mid < a[2] && y - 0.3 * size > a[1] && y - 0.3 * size < a[3]).map(|l| l.1.clone());
        Look {
            family: face.family,
            face: glyph.font,
            // Letters come out as wide as they were also where the size is rounded.
            apart: apart * letter.size + 0.47 * (letter.size - crate::office::fit::halves(letter.size)),
            bold,
            italic,
            under,
            struck,
            size: grown * if raised == 0 { letter.size } else { size },
            nepali: if letter.text.chars().any(nepali) { self.nepali(glyph.font) } else { "" },
            rgb,
            raised,
            behind: behind.map(|b| b.0),
            link,
        }
    }

    /// The lines and coloured boxes that a line of text may have to do with.
    fn near(&self, block: &Block, line: &Line) -> Near {
        let (x0, y) = self.point(block, line.x0, line.y);
        let (x1, _) = self.point(block, line.x1, line.y);
        let size = line.size;
        Near {
            flat: self.rules.flat.iter().filter(|r| !r.edge && (r.at - y).abs() < size && r.to > x0 - size && r.from < x1 + size).copied().collect(),
            fills: self.rules.fills.iter().filter(|(a, _, _)| a[1] < y + size && a[3] > y - 2.0 * size && a[2] > x0 - size && a[0] < x1 + size && a[3] - a[1] < 3.0 * size).copied().collect(),
        }
    }

    /// Whether a line goes under words of the block and not on past them: those of a table do.
    fn under(&mut self, block: &Block, r: &Rule) -> bool {
        let (r, slack) = (*r, 0.35 * block.lines[0].size + 1.5);
        let mine = block.lines.iter().any(|l| {
            let (x0, y) = self.point(block, l.x0, l.y);
            let (x1, _) = self.point(block, l.x1, l.y);
            r.from > x0 - slack && r.to < x1 + slack && (r.at - y).abs() < 0.5 * l.size
        });
        if mine {
            self.used.insert(r.shape);
        }
        mine
    }

    /// A colour that is behind some words of a line, and not behind a cell or a whole column.
    fn marks_words(&self, block: &Block, a: &Area) -> bool {
        block.lines.iter().any(|l| {
            let (x0, y) = self.point(block, l.x0, l.y);
            let (x1, _) = self.point(block, l.x1, l.y);
            y > a[1] && y < a[3] + 0.1 * l.size && a[0] > x0 - 0.35 * l.size && a[2] < x1 + 0.35 * l.size
        })
    }

    /// Two spaces where the page has two: without them the next line's first word would come up.
    fn spaces(&self, one: &Word, next: &Word) -> &'static str {
        let t = &self.layout.trace;
        let (Some(from), Some(to)) = (one.letters.last().and_then(|l| l.glyphs.last()), next.letters.first().and_then(|l| l.glyphs.first())) else { return " " };
        let blank = |g: usize| t.fonts[t.glyphs[g].font].font.says(t.glyphs[g].code).is_some_and(|s| s.trim().is_empty());
        if to.saturating_sub(*from) == 3 && blank(from + 1) && blank(from + 2) { "  " } else { " " }
    }

    /// The text of lines by its looks, where it breaks, and where which letter stands.
    fn runs(&mut self, block: &Block, lines: &[Line]) -> (Vec<Run>, Vec<usize>, Vec<Spot>) {
        let mut count = 0;
        let mut spots = Vec::new();
        let mut breaks = Vec::new();
        let mut out: Vec<Run> = Vec::new();
        let mut add = |text: &str, look: Option<Look>, count: &mut usize| { *count += text.chars().count(); match (out.last_mut(), look) {
            (Some(last), None) => last.text.push_str(text),
            (Some(last), Some(look)) if last.look == look => last.text.push_str(text),
            (_, Some(look)) => out.push(Run { text: text.to_owned(), look }),
            (None, None) => {}
        } };
        let mut soft = false;
        for (i, line) in lines.iter().enumerate() {
            let near = self.near(block, line);
            for (j, word) in line.words.iter().enumerate() {
                if (i > 0 || j > 0) && !word.close && !soft {
                    let between = if i > 0 && j == 0 { if ended(block, i - 1) { "\n" } else { " " } } else { self.spaces(&line.words[j - 1], word) };
                    // The stroke that ends a sentence begins no line.
                    let between = if between == " " && word.letters[0].text.starts_with('।') { "\u{a0}" } else { between };
                    add(between, None, &mut count);
                }
                if i > 0 && j == 0 {
                    breaks.push(count);
                }
                spots.push((count, self.point(block, word.x0(), line.y).0, self.point(block, word.x1(), line.y).0));
                let last = word.letters.len().saturating_sub(1);
                soft = word.cut && i + 1 < lines.len() && last > 0;
                for (k, letter) in word.letters.iter().enumerate() {
                    let mut look = self.look(block, letter, line.size, line.y, &near);
                    let own = signs::own(&self.layout.trace.fonts[self.layout.trace.glyphs[letter.glyphs[0]].font].font.face.family).is_some();
                    if letter.text.chars().any(|c| c == '\u{fffd}' || !own && odd(c)) {
                        // It stays as it is drawn, and the text leaves room for it.
                        let ((x0, y), (x1, _)) = (self.point(block, letter.x0, letter.y), self.point(block, letter.x1, letter.y));
                        self.odd.push(self.frame.back([x0 - 0.03 * letter.size, y - 0.95 * letter.size, x1 + 0.03 * letter.size, y + 0.3 * letter.size]));
                        look.apart = x1 - x0 - 0.25 * letter.size;
                        add("\u{a0}", Some(look), &mut count);
                        continue;
                    }
                    self.taken.extend(&letter.glyphs);
                    if own {
                        // Some files say the letter that the key of the sign has.
                        let text: String = letter.text.chars().map(|c| if matches!(u32::from(c), 0x21..=0xff) { char::from_u32(0xf000 + u32::from(c)).unwrap_or(c) } else { c }).collect();
                        add(&text, Some(look), &mut count);
                        continue;
                    }
                    if soft && k == last && letter.text.chars().all(hyphen) {
                        add("\u{ad}", None, &mut count);
                    } else {
                        add(&letter.text, Some(look), &mut count);
                    }
                }
            }
        }
        (out, breaks, spots)
    }

    fn para(&mut self, block: &Block) -> Para {
        let lines: Vec<(f64, f64, f64)> = block.lines.iter().map(|l| {
            let (x0, y) = self.point(block, l.x0, l.y);
            (x0, self.point(block, l.x1, l.y).0, y)
        }).collect();
        let size = {
            // What most of its letters have.
            let mut sizes: Vec<f64> = block.lines.iter().flat_map(Line::letters).map(|l| l.size).collect();
            sizes.sort_by(f64::total_cmp);
            sizes.get(sizes.len() / 2).copied().unwrap_or(10.0)
        };
        let sign = (!block.marker.is_empty()).then(|| {
            let glyph = &self.layout.trace.glyphs[block.marker[0]];
            let (x, y) = self.frame.point(self.page.to_shown(glyph.m[4], glyph.m[5]));
            let letter = Letter { text: block.sign.clone(), glyphs: block.marker.clone(), x0: 0.0, x1: 0.0, y: 0.0, size: glyph.size() };
            self.taken.extend(&block.marker);
            let look = self.look(block, &letter, glyph.size(), 0.0, &Near::default());
            let _ = y;
            (vec![Run { text: block.sign.trim().to_owned(), look: Look { under: false, struck: false, behind: None, link: None, raised: 0, ..look } }], x)
        });
        let edge = |x: f64| self.point(block, x, block.lines[0].y).0;
        let (left, right) = (edge(block.left), edge(block.right));
        let x0 = lines.iter().skip(1).map(|l| l.0).fold(f64::MAX, f64::min);
        let x0 = if block.align == Align::Left || block.align == Align::Both { if x0 < f64::MAX { x0 } else { lines[0].0 } } else { left };
        let x1 = lines.iter().map(|l| l.1).fold(right, f64::max);
        let tight = block.lines.windows(2).zip(&lines).enumerate().filter(|(i, _)| !ended(block, *i)).map(|(_, (w, l))| {
            let next = &w[1].words[0];
            l.1 + if next.close { 0.0 } else { 0.22 * size } + next.x1() - next.x0()
        });
        let tight = tight.fold(f64::MAX, f64::min);
        let (runs, breaks, spots) = self.runs(block, &block.lines);
        Para {
            runs,
            breaks,
            spots,
            align: block.align,
            x0: x0.min(x1),
            x1,
            tight,
            first: lines[0].0,
            lead: if lines.len() > 1 { (lines[lines.len() - 1].2 - lines[0].2) / (lines.len() - 1) as f64 } else { 0.0 },
            lines,
            size,
            sign,
            back: block.back,
            stops: Vec::new(),
            heading: 0,
        }
    }
}

impl Reader<'_> {
    /// A page number at the place where the other pages have theirs.
    fn lone_number(&self, block: &Block, area: &Area, heads: &Heads) -> bool {
        heads.number.is_some_and(|place| within(area, &place) > 0.9) && block.lines.len() == 1 && block.lines[0].words.len() == 1 && block.text().chars().all(char::is_numeric)
    }
}

/// Takes the number of the page out of a line of text that it stands in.
fn numbered(r: &Reader, blocks: Vec<Block>, heads: &Heads) -> Vec<Block> {
    let Some(place) = heads.number else { return blocks };
    let mut out = Vec::with_capacity(blocks.len());
    for mut block in blocks {
        let turn = block.turn;
        let mut found = Vec::new();
        if cross(&r.shown(block.area()), &place) {
            for line in block.lines.iter_mut().filter(|l| l.words.len() > 1) {
                let of = |w: &Word| Block { kind: Kind::Line, lines: vec![Line { words: vec![w.clone()], x0: w.x0(), x1: w.x1(), y: w.letters[0].y, size: w.letters[0].size }], marker: Vec::new(), sign: String::new(), align: Align::Left, left: w.x0(), right: w.x1(), lead: 0.0, turn, back: false, cell: None, again: false };
                let is = |w: &Word| w.text().chars().all(char::is_numeric) && w.text().chars().count() < 5 && (w.letters[0].size - line.size).abs() > 0.05 * line.size;
                if let Some(at) = line.words.iter().position(|w| is(w) && within(&r.shown(of(w).area()), &place) > 0.9) {
                    found.push(of(&line.words[at]));
                    line.words.remove(at);
                }
            }
        }
        out.push(block);
        out.extend(found);
    }
    out
}

/// Reads a page. `heads` are the places that belong to its head and foot.
#[must_use]
#[allow(clippy::too_many_lines)] // one step after the other, each with what the last one left
pub fn read(doc: &Doc, page: &Page, heads: &Heads) -> (Sheet, Trace) {
    let layout = crate::edit::layout::read(doc, page);
    let mut r = Reader { doc, page: *page, layout, size: page.size(), rules: Rules::default(), fonts: HashMap::new(), apart: HashMap::new(), sizes: HashMap::new(), latin: HashMap::new(), links: Vec::new(), used: HashSet::new(), taken: HashSet::new(), odd: Vec::new(), frame: Turn::None };
    r.rules = r.rules();
    r.links = r.links();
    let whole = [0.0, 0.0, r.size.0, r.size.1];
    let blocks = std::mem::take(&mut r.layout.blocks);
    let letters = blocks.iter().flat_map(|b| &b.lines).flat_map(Line::letters).count();
    let mut doubts = Vec::new();
    let (flowing, turned): (Vec<Block>, Vec<Block>) = blocks.into_iter().filter(|b| within(&r.shown(b.area()), &whole) > 0.3).partition(|b| r.level(b));
    // What cannot be read stays as it looks.
    let (dumb, flowing): (Vec<Block>, Vec<Block>) = flowing.into_iter().partition(|b| unread(b) || r.untold(b));
    doubts.extend(dumb.iter().map(|b| Doubt { why: Why::Letters, area: r.shown(b.area()) }));
    let flowing = numbered(&r, flowing, heads);
    let flowing = crate::office::columns::apart(nested(flowing));
    r.measure(&flowing);
    let boxes: Vec<Area> = flowing.iter().map(|b| r.shown(b.area())).collect();
    // Words that run up or down in a cell are what it holds.
    let (upright, turned) = {
        let first = if turned.iter().any(|b| r.turn(b) != Turn::None) { table::ruled(&r.rules, &boxes, &[]) } else { Vec::new() };
        turned.into_iter().partition::<Vec<Block>, _>(|b| r.turn(b) != Turn::None && !unread(b) && !r.untold(b) && {
            let a = r.shown(b.area());
            table::cell_of(&first, &a).is_some_and(|(t, c)| within(&a, &first[t].room(&first[t].cells[c])) > 0.7)
        })
    };
    r.measure(&upright);
    let turned: Vec<Block> = turned.into_iter().chain(dumb).collect();
    let mut shown = r.figures(&flowing, &boxes, &turned);
    // Words in a drawing stay in it.
    let kept: Vec<usize> = (0..flowing.len()).filter(|&i| !shown.iter().any(|s| s.1 && within(&boxes[i], &s.0.area) > 0.7)).collect();
    let (edge, kept): (Vec<usize>, Vec<usize>) = kept.into_iter().partition(|&i| heads.at_top(&boxes[i]) || heads.at_foot(&boxes[i]) || r.lone_number(&flowing[i], &boxes[i], heads));
    let mut head = Edge::default();
    let mut foot = Edge::default();
    for i in edge {
        let para = Piece::Para(leaders(r.para(&flowing[i])));
        if heads.at_top(&boxes[i]) { head.pieces.push(para) } else { foot.pieces.push(para) }
    }
    let standing: Vec<Area> = upright.iter().map(|b| r.shown(b.area())).collect();
    let ruled = table::ruled(&r.rules, &kept.iter().map(|&i| boxes[i]).collect::<Vec<_>>(), &shown.iter().map(|s| s.0.area).collect::<Vec<_>>());
    for t in &ruled {
        r.used.extend(&t.shapes);
    }
    // The paragraphs of each cell, and those of no table.
    let mut cells: HashMap<(usize, usize), Vec<Para>> = HashMap::new();
    let mut free: Vec<Para> = Vec::new();
    for &i in &kept {
        let para = leaders(r.para(&flowing[i]));
        match table::cell_of(&ruled, &boxes[i]) {
            Some(at) => cells.entry(at).or_default().push(para),
            None => free.push(para),
        }
    }
    let mut turns: HashMap<(usize, usize), (Turn, Vec<Para>)> = HashMap::new();
    for (b, a) in upright.iter().zip(standing) {
        let turn = r.turn(b);
        // Words that run level beside them keep the cell for themselves.
        match table::cell_of(&ruled, &a).filter(|at| !cells.contains_key(at) && turns.get(at).is_none_or(|t| t.0 == turn)) {
            Some(at) => {
                (r.frame, r.rules) = (turn, Rules::default());
                let para = r.para(b);
                r.frame = Turn::None;
                turns.entry(at).or_insert_with(|| (turn, Vec::new())).1.push(para);
            }
            None => shown.push((Shown { area: a, source: None, ground: false }, false)),
        }
    }
    r.rules = r.rules();
    let mut pieces: Vec<Piece> = Vec::new();
    for (t, mut one) in ruled.into_iter().enumerate() {
        for (c, cell) in one.cells.iter_mut().enumerate() {
            let mut paras = cells.remove(&(t, c)).unwrap_or_default();
            for p in &mut paras {
                // A number that hangs before one line of a cell says where the line begins.
                if let (Some((_, x)), Align::Center | Align::Right) = (&p.sign, p.align) {
                    (p.align, p.x0) = (Align::Left, *x);
                }
            }
            cell.pieces = arrange(paras.into_iter().map(Piece::Para).collect(), &[]);
            if let Some((turn, paras)) = turns.remove(&(t, c)) {
                (cell.turn, cell.pieces) = (turn, arrange(paras.into_iter().map(Piece::Para).collect(), &[]));
            }
        }
        table::named(&mut one, &mut free);
        pieces.push(Piece::Table(one));
    }
    pieces.extend(free.into_iter().map(Piece::Para));
    let lined: Vec<(Vec<f64>, Vec<f64>)> = pieces.iter().filter_map(|p| if let Piece::Table(t) = p { Some((t.xs.clone(), t.ys.clone())) } else { None }).collect();
    let hidden: Vec<Area> = shown.iter().map(|s| s.0.area).collect();
    let marks = r.marks(&hidden);
    let mut pictures: Vec<Shown> = shown.drain(..).map(|s| s.0).collect();
    let text = pictures.len();
    for area in std::mem::take(&mut r.odd) {
        // Those beside each other are one.
        match pictures[text..].last_mut().filter(|p| (p.area[1] - area[1]).abs() < 1.0 && area[0] - p.area[2] < 1.0 && area[0] >= p.area[0]) {
            Some(p) => p.area = joined(p.area, area),
            None => pictures.push(Shown { area, source: None, ground: false }),
        }
    }
    doubts.extend(pictures[text..].iter().map(|p| Doubt { why: Why::Letters, area: p.area }));
    // A picture that has its place to itself stands in the text.
    let boxes: Vec<Area> = pieces.iter().map(|p| p.area(&pictures)).collect();
    let mut loose = Vec::new();
    for (i, s) in pictures.iter().enumerate() {
        let a = s.area;
        if i >= text {
            loose.push(i);
            continue;
        }
        if heads.at_top(&a) {
            head.pictures.push(i);
            continue;
        }
        if heads.at_foot(&a) {
            foot.pictures.push(i);
            continue;
        }
        let alone = !s.ground && a[3] - a[1] > 8.0 && !boxes.iter().any(|b| cross(b, &[a[0] - 2.0, a[1] + 1.0, a[2] + 2.0, a[3] - 1.0]))
            && !pictures.iter().enumerate().any(|(j, o)| j != i && j < text && cross(&o.area, &a))
            && !marks.iter().any(|m| m.fill.is_some() && cross(&m.area, &a));
        if alone {
            pieces.push(Piece::Picture(i));
        } else {
            loose.push(i);
        }
    }
    if letters < 8 && pictures.iter().any(|p| p.ground) {
        doubts.push(Doubt { why: Why::Scan, area: whole });
    }
    let grounds: Vec<Area> = r.rules.fills.iter().filter(|f| f.1 != 0xff_ffff && f.0[3] - f.0[1] < 60.0).map(|f| f.0).collect();
    let mut bands = bands(pieces, r.size, &pictures, &grounds, &mut loose);
    for piece in bands.iter_mut().flat_map(|b| &mut b.columns).flat_map(|c| &mut c.pieces) {
        dress(piece, &r.rules, &mut r.used);
    }
    head.pieces = arrange(head.pieces, &pictures);
    foot.pieces = arrange(foot.pieces, &pictures);
    // The largest lie lowest.
    loose.sort_by(|&a, &b| { let size = |i: usize| { let a = pictures[i].area; (a[2] - a[0]) * (a[3] - a[1]) }; size(b).total_cmp(&size(a)) });
    let faces = (0..r.layout.trace.fonts.len()).map(|f| r.face(f)).collect();
    // The corners of a table's lines are drawn by themselves in some files.
    let on = |at: &[f64], v: f64| at.iter().any(|a| (a - v).abs() < 2.5);
    let corner = |a: &Area| a[2] - a[0] <= THIN && a[3] - a[1] <= THIN && lined.iter().any(|(xs, ys)| on(xs, a[0]) && on(ys, a[1]));
    let marks = r.marks(&hidden).into_iter().filter(|m| !corner(&m.area)).collect::<Vec<_>>();
    let (top, marks): (Vec<Mark>, Vec<Mark>) = marks.into_iter().partition(|m| heads.at_top(&m.area));
    let (low, marks): (Vec<Mark>, Vec<Mark>) = marks.into_iter().partition(|m| heads.at_foot(&m.area));
    (head.marks, foot.marks) = (top, low);
    (Sheet { size: r.size, bands, marks, pictures, loose, taken: r.taken, head, foot, doubts, faces, number: None, letters }, r.layout.trace)
}

/// Puts a letter or two that stand by themselves among those of a line into it: the A and E of LaTeX, a sign over another.
fn nested(blocks: Vec<Block>) -> Vec<Block> {
    let letters = |b: &Block| b.lines.iter().flat_map(Line::letters).count();
    let (small, mut out): (Vec<Block>, Vec<Block>) = blocks.into_iter().partition(|b| b.lines.len() == 1 && b.marker.is_empty() && letters(b) < 4);
    for one in small {
        let l = &one.lines[0];
        let mid = f64::midpoint(l.x0, l.x1);
        let host = out.iter_mut().filter(|b| b.turn == one.turn).flat_map(|b| &mut b.lines).find(|h| {
            // The number of a note, before or behind the words it is about.
            let beside = l.size < 0.85 * h.size && (-0.1..0.62).contains(&((l.y - h.y) / h.size))
                && ((l.x1 - h.x0).abs() < 0.5 * h.size || (l.x0 - h.x1).abs() < 0.5 * h.size);
            beside || mid > h.x0 && mid < h.x1 && l.size < 1.05 * h.size && (l.y - h.y).abs() < 0.7 * h.size
                && h.words.iter().any(|w| l.x0 < w.x1() + 0.1 * h.size && l.x1 > w.x0() - 0.1 * h.size)
        });
        let Some(host) = host else {
            out.push(one);
            continue;
        };
        let word = host.words.iter_mut().min_by(|a, b| {
            let far = |w: &Word| (w.x0() - mid).max(mid - w.x1()).max(0.0);
            far(a).total_cmp(&far(b))
        });
        if let Some(word) = word {
            for letter in l.letters() {
                let at = word.letters.iter().position(|o| o.x0 > letter.x0).unwrap_or(word.letters.len());
                word.letters.insert(at, letter.clone());
            }
            host.x0 = host.x0.min(l.x0);
            host.x1 = host.x1.max(l.x1);
        }
    }
    out
}

/// Dots that lead to a page number are a tab that shows them.
fn leaders(mut p: Para) -> Para {
    let text = p.text();
    let dots = |c: char| matches!(c, '.' | '\u{2026}' | '\u{b7}');
    if !text.contains("..") && !text.contains(". . .") && !text.contains('\u{2026}') || text.contains('\t') {
        return p;
    }
    // Where such a row of dots begins and ends, over all runs.
    let all: Vec<char> = text.chars().collect();
    let mut cuts: Vec<(usize, usize)> = Vec::new();
    let mut i = 0;
    while i < all.len() {
        if !dots(all[i]) {
            i += 1;
            continue;
        }
        let from = i;
        while i < all.len() && (dots(all[i]) || all[i] == ' ') {
            i += 1;
        }
        let count = all[from..i].iter().filter(|c| dots(**c)).count();
        let tail = all[i..].iter().take_while(|c| **c != '\n').count();
        if count >= 4 && tail <= 8 && from > 0 {
            let from = from - all[..from].iter().rev().take_while(|c| **c == ' ').count();
            cuts.push((from, i));
        }
    }
    if cuts.is_empty() || p.back {
        return p;
    }
    let mut at = 0;
    for run in &mut p.runs {
        let mut out = String::new();
        for c in run.text.chars() {
            match cuts.iter().find(|(a, b)| (*a..*b).contains(&at)) {
                Some((a, _)) if *a == at => out.push('\t'),
                Some(_) => {}
                None => out.push(c),
            }
            at += 1;
        }
        run.text = out;
    }
    p.runs.retain(|r| !r.text.is_empty());
    let end = p.lines.iter().map(|l| l.1).fold(f64::MIN, f64::max);
    p.breaks.clear();
    p.spots.clear();
    p.stops = vec![Stop { at: end, ends: true, dots: true }];
    p.align = Align::Left;
    p
}

/// Not a letter, and nobody knows what it shows.
fn odd(c: char) -> bool {
    matches!(u32::from(c), 0..=0x1f | 0x7f..=0x9f | 0xe000..=0xf8ff | 0xfffd | 0xf_0000..)
}

/// Letters that the file gives no meaning to, or only signs for private use.
fn unread(block: &Block) -> bool {
    let (mut dumb, mut all) = (0, 0);
    for c in block.lines.iter().flat_map(Line::letters).flat_map(|l| l.text.chars()) {
        all += 1;
        dumb += usize::from(odd(c));
    }
    dumb * 4 > all
}

/// Gives a table without lines of its own the ones around it, and each table's cells their alignment.
fn dress(piece: &mut Piece, rules: &Rules, used: &mut HashSet<usize>) {
    let Piece::Table(t) = piece else { return };
    if !t.ruled {
        table::dressed(t, rules, used);
    }
    table::align(t);
    for inner in t.cells.iter_mut().flat_map(|c| &mut c.pieces) {
        dress(inner, rules, used);
    }
}

impl Reader<'_> {
    /// Most of its letters are of a font from before Unicode that can't be read yet.
    fn untold(&self, block: &Block) -> bool {
        let t = &self.layout.trace;
        let (mut old, mut all) = (0, 0);
        for l in block.lines.iter().flat_map(Line::letters).filter(|l| !l.text.trim().is_empty()) {
            all += 1;
            let font = t.glyphs[l.glyphs[0]].font;
            old += usize::from(!self.layout.reads(font) && signs::untold(&t.fonts[font].font.face.family) && !l.text.chars().any(nepali));
        }
        old * 3 > all
    }

    /// What has to be painted: pictures, and drawings with the words in them. The second: it is a drawing.
    fn figures(&mut self, blocks: &[Block], boxes: &[Area], turned: &[Block]) -> Vec<(Shown, bool)> {
        let t = &self.layout.trace;
        let whole = [0.0, 0.0, self.size.0, self.size.1];
        let clip = |a: Area| [a[0].max(0.0), a[1].max(0.0), a[2].min(whole[2]), a[3].min(whole[3])];
        // Shapes that are neither boxes nor straight lines, shadings, and words that run another way.
        let mut parts: Vec<(Area, Vec<usize>)> = Vec::new();
        for (i, s) in t.shapes.iter().enumerate().filter(|(_, s)| (s.curved || s.slanted) && !s.round && !s.soft) {
            let a = self.shown(crate::edit::trace::common(s.area, s.clip));
            let bare = s.fill.is_none_or(|f| f == 0xff_ffff) && s.stroke.is_none();
            if !bare && a[2] > a[0] && a[3] > a[1] && within(&whole, &a) < 0.8 {
                parts.push((clip(a), vec![i]));
            }
        }
        for d in t.drawn.iter().filter(|d| !d.picture) {
            let a = self.shown(crate::edit::trace::common(d.area, d.clip));
            if a[2] > a[0] && a[3] > a[1] && within(&whole, &a) < 0.8 {
                parts.push((clip(a), Vec::new()));
            }
        }
        for b in turned {
            parts.push((clip(self.shown(b.area())), Vec::new()));
        }
        // Those that nearly touch are one drawing.
        const NEAR: f64 = 5.0;
        let mut groups: Vec<(Area, Vec<usize>)> = Vec::new();
        for (area, shapes) in parts {
            let (mut area, mut shapes) = (area, shapes);
            loop {
                let wide = [area[0] - NEAR, area[1] - NEAR, area[2] + NEAR, area[3] + NEAR];
                let Some(i) = groups.iter().position(|g| cross(&g.0, &wide)) else { break };
                let (other, more) = groups.swap_remove(i);
                area = joined(area, other);
                shapes.extend(more);
            }
            groups.push((area, shapes));
        }
        let mut out: Vec<(Shown, bool)> = Vec::new();
        for (area, mut shapes) in groups {
            if area[2] - area[0] < 1.0 && area[3] - area[1] < 1.0 {
                continue;
            }
            // The straight lines in it are part of it: axes, bars, arrows.
            for (i, s) in t.shapes.iter().enumerate() {
                if within(&self.shown(s.area), &[area[0] - 1.0, area[1] - 1.0, area[2] + 1.0, area[3] + 1.0]) > 0.98 {
                    shapes.push(i);
                }
            }
            // A drawing under a page's text is its ground.
            let over: usize = blocks.iter().zip(boxes).filter(|(_, a)| within(a, &area) > 0.7).map(|(b, _)| {
                // Labels are short; what is longer is read.
                let text = b.text();
                if b.lines.len() > 2 || text.split_whitespace().filter(|w| w.chars().filter(|c| c.is_alphabetic()).count() > 1).count() > 4 { text.chars().count() } else { 0 }
            }).sum();
            // So are large words that run slanted across it, and one whose edges cut through several texts.
            let slanted = turned.iter().filter(|b| b.turn.0.abs() > 0.05 && b.turn.1.abs() > 0.05).map(|b| self.shown(b.area()));
            let size = |a: Area| (a[2] - a[0]) * (a[3] - a[1]);
            let across = slanted.filter(|a| within(a, &area) > 0.9).map(size).sum::<f64>() > 0.5 * size(area) && boxes.iter().any(|a| cross(a, &area));
            let cut = boxes.iter().filter(|a| (0.1..0.9).contains(&within(a, &area))).count() > 3;
            // One shading, with whatever else has its very shape, is a colored box.
            let near = |a: &Area| a.iter().zip(&area).all(|(a, b)| (a - b).abs() < 4.0);
            let shaded = t.drawn.iter().any(|d| !d.picture && near(&self.shown(crate::edit::trace::common(d.area, d.clip)))) && shapes.iter().all(|&i| near(&self.shown(t.shapes[i].area)));
            let ground = over > 120 || across || cut || shaded || self.watermark(&shapes) && boxes.iter().any(|a| cross(a, &area));
            self.used.extend(shapes);
            out.push((Shown { area, source: None, ground }, !ground));
        }
        for p in pictures(t) {
            let area = clip(self.shown(p.area));
            if area[2] - area[0] < 2.0 || area[3] - area[1] < 2.0 {
                continue;
            }
            // One that a drawing holds is painted with it.
            if out.iter().any(|o| within(&area, &o.0.area) > 0.95) {
                continue;
            }
            out.retain(|o| within(&o.0.area, &area) < 0.95 || o.0.ground);
            // Upright and whole, it can go into the file as it is.
            let source = match p.parts[..] {
                [i] => {
                    let d = &t.drawn[i];
                    let whole = p.area.iter().zip(&d.area).all(|(a, b)| (a - b).abs() < 0.5);
                    d.id.filter(|_| whole && self.page.turns == 0 && d.at[0] > 0.0 && d.at[3] > 0.0 && d.at[1].abs() + d.at[2].abs() < 1e-3 * d.at[0])
                }
                _ => None,
            };
            out.push((Shown { area, source, ground: p.ground }, false));
        }
        out
    }

    /// Lines and boxes that nothing else draws.
    /// Whether these shapes are the letters of one line of words that runs slanted.
    fn watermark(&self, shapes: &[usize]) -> bool {
        let t = &self.layout.trace;
        let drawn: Vec<&crate::edit::trace::Shape> = shapes.iter().map(|&i| &t.shapes[i]).filter(|s| s.curved || s.slanted).collect();
        if drawn.len() < 6 || drawn.iter().any(|s| s.fill != drawn[0].fill || s.stroke.is_some()) {
            return false;
        }
        let at: Vec<(f64, f64)> = drawn.iter().map(|s| self.shown(s.area)).map(|a| (f64::midpoint(a[0], a[2]), f64::midpoint(a[1], a[3]))).collect();
        let first = at[0];
        let far = at.iter().copied().max_by(|a, b| (a.0 - first.0).hypot(a.1 - first.1).total_cmp(&(b.0 - first.0).hypot(b.1 - first.1))).unwrap_or(first);
        let (dx, dy) = (far.0 - first.0, far.1 - first.1);
        let long = dx.hypot(dy);
        long > 100.0 && dx.abs() > 0.15 * long && dy.abs() > 0.15 * long && at.iter().all(|p| ((p.0 - first.0) * dy - (p.1 - first.1) * dx).abs() < 0.1 * long * long)
    }

    fn marks(&self, pictures: &[Area]) -> Vec<Mark> {
        let mut out: Vec<Mark> = Vec::new();
        let whole = [0.0, 0.0, self.size.0, self.size.1];
        for (i, s) in self.layout.trace.shapes.iter().enumerate() {
            if self.used.contains(&i) || ((s.curved || s.slanted) && !s.round && !s.soft) || (s.fill.is_none() && s.stroke.is_none()) {
                continue;
            }
            let clip = self.shown(s.clip);
            for part in &s.parts {
                let p = self.shown(*part);
                let p = [p[0].max(clip[0]).max(0.0), p[1].max(clip[1]).max(0.0), p[2].min(clip[2]).min(whole[2]), p[3].min(clip[3]).min(whole[3])];
                let (w, h) = (p[2] - p[0], p[3] - p[1]);
                if w < 0.0 || h < 0.0 || (w < 1.0 && h < 1.0) || pictures.iter().any(|a| within(&p, a) > 0.98 || within(&p, a) > 0.85 && within(a, &p) > 0.85) {
                    continue;
                }
                if w <= THIN || h <= THIN || h <= THICK && w > 6.0 * h || w <= THICK && h > 6.0 * w {
                    let rgb = s.fill.or(s.stroke).unwrap_or(0);
                    if rgb != 0xff_ffff {
                        out.push(Mark { area: p, fill: Some(rgb), line: None, round: false });
                    }
                    continue;
                }
                // White paper is there without it, unless it lies on something.
                let fill = s.fill.filter(|f| *f != 0xff_ffff || out.iter().any(|m| m.fill.is_some() && cross(&m.area, &p)));
                let line = s.stroke.filter(|_| s.fill != s.stroke).map(|rgb| (0.75, rgb));
                if fill.is_some() || line.is_some() {
                    out.push(Mark { area: p, fill, line, round: s.round || s.soft });
                }
            }
        }
        out.truncate(2000);
        out
    }
}

/// Puts what stands in one column or cell in its order: one after the other, and in a table what stands side by side.
#[must_use]
pub fn arrange(mut pieces: Vec<Piece>, pictures: &[Shown]) -> Vec<Piece> {
    if pieces.len() < 2 {
        return pieces;
    }
    let area = |p: &Piece| p.area(pictures);
    pieces.sort_by(|a, b| area(a)[1].total_cmp(&area(b)[1]).then(area(a)[0].total_cmp(&area(b)[0])));
    // What is as high as something before it is beside it.
    let mut groups: Vec<(f64, Vec<Piece>)> = Vec::new();
    for p in pieces {
        let a = area(&p);
        let slack = 0.3 * (a[3] - a[1]).min(12.0);
        match groups.last_mut() {
            Some((low, held)) if a[1] < *low - slack => {
                *low = low.max(a[3]);
                held.push(p);
            }
            _ => groups.push((a[3], vec![p])),
        }
    }
    // Rows that follow each other and have their parts under each other are a table.
    let mut out: Vec<Piece> = Vec::new();
    let mut rows: Vec<Vec<Piece>> = Vec::new();
    for (_, group) in groups {
        if group.len() > 1 {
            // Dots between two parts lead from one to the other: that is a line, and no row of a table.
            if group.iter().any(table::dotted) {
                out.extend(table::rows(std::mem::take(&mut rows), pictures));
                out.push(table::side_by_side(group, pictures));
            } else {
                rows.push(group);
            }
            continue;
        }
        // One part alone may belong to the rows around it: a heading in the table, a second line in a cell.
        out.extend(table::rows(std::mem::take(&mut rows), pictures));
        out.extend(group);
    }
    out.extend(table::rows(rows, pictures));
    out
}

/// Takes out the pictures that have words beside them: those keep their place, and the words theirs.
fn beside(pieces: Vec<Piece>, pictures: &[Shown], loose: &mut Vec<usize>) -> Vec<Piece> {
    let others: Vec<Area> = pieces.iter().filter(|p| !matches!(p, Piece::Picture(_))).map(|p| p.area(pictures)).collect();
    pieces.into_iter().filter(|p| {
        let Piece::Picture(i) = p else { return true };
        let a = pictures[*i].area;
        let level = |o: &Area| o[3].min(a[3]) - o[1].max(a[1]) > 0.3 * (o[3] - o[1]).min(a[3] - a[1]);
        let free = !others.iter().any(level);
        if !free {
            loose.push(*i);
        }
        free
    }).collect()
}

/// A free strip between two columns: from, to, top, bottom.
type Gutter = [f64; 4];

/// Parts a page into bands, each with its columns.
fn bands(pieces: Vec<Piece>, size: (f64, f64), pictures: &[Shown], grounds: &[Area], loose: &mut Vec<usize>) -> Vec<Band> {
    let mut gutters = gutters(&pieces, size, pictures);
    // Rows on a ground of their own go across them: those are columns of a table.
    gutters.retain(|g| grounds.iter().filter(|f| f[0] < g[0] - 10.0 && f[2] > g[1] + 10.0 && f[1] > g[2] - 5.0 && f[3] < g[3] + 5.0).count() < 3);
    let mut cuts: Vec<f64> = vec![0.0, size.1];
    cuts.extend(gutters.iter().flat_map(|g| [g[2] - 0.5, g[3] + 0.5]));
    cuts.sort_by(f64::total_cmp);
    cuts.dedup_by(|a, b| (*a - *b).abs() < 1.0);
    let mut left: Vec<Option<Piece>> = pieces.into_iter().map(Some).collect();
    let mut out: Vec<Band> = Vec::new();
    for w in cuts.windows(2) {
        let (y0, y1) = (w[0], w[1]);
        let mut act: Vec<&Gutter> = gutters.iter().filter(|g| g[2] - 1.0 < y0 + 1.0 && g[3] + 1.0 > y1 - 1.0).collect();
        act.sort_by(|a, b| a[0].total_cmp(&b[0]));
        let mut edges = vec![0.0];
        edges.extend(act.iter().flat_map(|g| [g[0], g[1]]));
        edges.push(size.0);
        let mut columns = Vec::new();
        for (c, e) in edges.chunks(2).enumerate() {
            let mut held = Vec::new();
            for slot in &mut left {
                let Some(p) = slot else { continue };
                let a = p.area(pictures);
                let (x, y) = (f64::midpoint(a[0], a[2]), f64::midpoint(a[1], a[3]));
                // The last column takes what is left, so that nothing is lost.
                if y >= y0 && (y < y1 || y1 >= size.1) && ((x >= e[0] - 1.0 && x <= e[1] + 1.0) || c * 2 + 2 == edges.len()) {
                    held.extend(slot.take());
                }
            }
            columns.push(Column { x0: e[0], x1: e[1], pieces: arrange(beside(held, pictures, loose), pictures) });
        }
        if columns.iter().any(|c| !c.pieces.is_empty()) {
            out.push(Band { y0, y1, columns });
        }
    }
    let rest: Vec<Piece> = left.into_iter().flatten().collect();
    if !rest.is_empty() {
        out.insert(0, Band { y0: 0.0, y1: 0.0, columns: vec![Column { x0: 0.0, x1: size.0, pieces: arrange(rest, pictures) }] });
    }
    out
}

/// The strips without text that part columns of running text.
#[allow(clippy::cast_possible_truncation, clippy::cast_sign_loss)]
fn gutters(pieces: &[Piece], size: (f64, f64), pictures: &[Shown]) -> Vec<Gutter> {
    struct Part {
        a: Area,
        letters: usize,
        solid: bool,
    }
    let mut parts: Vec<Part> = Vec::new();
    for p in pieces {
        match p {
            Piece::Para(p) => {
                let count = p.text().chars().count() / p.lines.len().max(1);
                parts.extend(p.lines.iter().map(|l| Part { a: [l.0.min(p.sign.as_ref().map_or(l.0, |s| s.1)), l.2 - 0.8 * p.size, l.1, l.2 + 0.25 * p.size], letters: count, solid: false }));
            }
            Piece::Picture(_) => {
                // Pictures alone make no column: those keep their place beside the text.
                let a = p.area(pictures);
                let words = |o: &Piece| !matches!(o, Piece::Picture(_)) && { let o = o.area(pictures); o[0] < a[2] && a[0] < o[2] };
                if pieces.iter().any(words) {
                    parts.push(Part { a, letters: 99, solid: true });
                }
            }
            Piece::Table(_) => parts.push(Part { a: p.area(pictures), letters: 99, solid: true }),
        }
    }
    let mut found: Vec<Gutter> = Vec::new();
    for x in (30..(size.0 as i64 - 30).max(31)).step_by(2) {
        let x = x as f64;
        let mut over: Vec<(f64, f64)> = parts.iter().filter(|p| p.a[0] < x + 3.0 && p.a[2] > x - 3.0).map(|p| (p.a[1], p.a[3])).collect();
        over.sort_by(|a, b| a.0.total_cmp(&b.0));
        over.push((size.1, size.1));
        let mut top = 0.0_f64;
        for (from, to) in over {
            if from - top > 60.0
                && let Some(g) = gutter(&parts.iter().map(|p| (p.a, p.letters, p.solid)).collect::<Vec<_>>(), x, top, from)
                && !found.iter().any(|f| f.iter().zip(&g).all(|(a, b)| (a - b).abs() < 0.5))
            {
                found.push(g);
            }
            top = top.max(to);
        }
    }
    found.sort_by(|a, b| (b[3] - b[2]).total_cmp(&(a[3] - a[2])));
    let mut out: Vec<Gutter> = Vec::new();
    for g in found {
        if !out.iter().any(|o| g[0].max(o[0]) < g[1].min(o[1]) && g[2].max(o[2]) < g[3].min(o[3])) {
            out.push(g);
        }
    }
    out
}

/// The strip around `x` between two heights, when text runs down on both sides of it.
fn gutter(parts: &[(Area, usize, bool)], x: f64, top: f64, bottom: f64) -> Option<Gutter> {
    let inside = |a: &Area| a[1] >= top - 1.0 && a[3] <= bottom + 1.0;
    let left: Vec<_> = parts.iter().filter(|p| p.0[2] <= x && inside(&p.0)).collect();
    let right: Vec<_> = parts.iter().filter(|p| p.0[0] >= x && inside(&p.0)).collect();
    if left.is_empty() || right.is_empty() {
        return None;
    }
    let from = left.iter().map(|p| p.0[2]).fold(f64::MIN, f64::max);
    let to = right.iter().map(|p| p.0[0]).fold(f64::MAX, f64::min);
    let high = |s: &[&(Area, usize, bool)]| {
        let (y0, y1) = s.iter().fold((f64::MAX, f64::MIN), |n, p| (n.0.min(p.0[1]), n.1.max(p.0[3])));
        (y0, y1)
    };
    let (l, r) = (high(&left), high(&right));
    if to - from < 6.0 || (l.1 - l.0).min(r.1 - r.0) < 55.0 {
        return None;
    }
    // Lines that go all the way to it, on both sides.
    let mut near: Vec<usize> = left.iter().filter(|p| p.0[2] > from - 130.0 && !p.2).map(|p| p.1).collect();
    let mut far: Vec<usize> = right.iter().filter(|p| p.0[0] < to + 10.0 && !p.2).map(|p| p.1).collect();
    near.sort_unstable();
    far.sort_unstable();
    let solid = |s: &[&(Area, usize, bool)]| s.iter().any(|p| p.2 && p.0[3] - p.0[1] > 60.0);
    let long = |s: &[usize]| s.len() > 3 && s[s.len() / 2] > 14;
    let runs = (long(&near) || solid(&left)) && (long(&far) || solid(&right));
    // Short lines with a row of others beside each of them are one more column of a table.
    let level = |p: &&&(Area, usize, bool), o: &&(Area, usize, bool)| (o.0[3] - p.0[3]).abs() < 2.0;
    let last = |one: &[&(Area, usize, bool)], rest: &[&(Area, usize, bool)]| {
        let lines: Vec<_> = one.iter().filter(|p| !p.2).collect();
        let short = lines.len() == one.len() && !lines.is_empty() && lines.iter().map(|p| p.1).max() < Some(28);
        short && lines.iter().filter(|p| rest.iter().filter(|o| level(p, o)).count() > 1).count() * 10 >= 7 * lines.len()
    };
    (runs && !last(&right, &left) && !last(&left, &right)).then(|| [from, to, l.0.min(r.0), l.1.max(r.1)])
}

/// Bold fonts whose name says so in a way of its own.
fn heavy(family: &str) -> bool {
    let name = family.to_lowercase().replace([' ', '_', '-'], "");
    ["himalb", "himallb", "ganess", "bold", "heavy"].iter().any(|n| name.contains(n))
}

/// A letter, sign or digit of Nepali and Hindi.
#[must_use]
pub fn nepali(c: char) -> bool {
    matches!(u32::from(c), 0x0900..=0x097f | 0x200c | 0x200d)
}

/// Text of a script whose letters join, or that a font for English lacks.
#[must_use]
pub fn complex(c: char) -> bool {
    syllabic(c) || right_to_left(c)
}
