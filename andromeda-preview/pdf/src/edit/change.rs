//! Changes the words of a block and sets it again the way it was set: only the lines that must move do, and what
//! stands below makes room when there are more of them.

use crate::doc::Doc;
use crate::edit::count;
use crate::edit::layout::{Align, Block, Kind, Layout, Letter, Rules, Word, ended, ideograph, page_box, right_to_left, syllabic};
use crate::edit::pen::{Case, Ink, Made};
use crate::edit::trace::{Area, Glyph, Trace, at, joined, trace};
use crate::edit::write::{Bars, Changes, Gap, Pen, Put, Set, share, write};
use crate::near::Type;
use crate::object::{Dict, Id, Obj, numbers};
use std::collections::{HashMap, HashSet};

/// Why a change was not made; the page is as it was.
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum Refused {
    /// The text needs more lines than there is room for under it.
    Room,
    /// No font here has these letters.
    Letters(String),
    /// There is no such block.
    Unknown,
    /// The contents are made in a way that can't be changed without a loss.
    Failed(String),
}

/// Letters that look alike, one after the other.
#[derive(Clone, Debug, PartialEq)]
pub struct Piece {
    pub text: String,
    pub look: Type,
    pub under: bool,
}

/// What came of a change.
#[derive(Clone, Debug, Default)]
pub struct Done {
    /// The block's box on the page from then on.
    pub area: Area,
    /// For each letter of the new text a caret can stand before, and behind the last: the letter's place in the text,
    /// and the foot and head of the caret on the page.
    pub carets: Vec<(usize, [f64; 4])>,
    /// Letters came from a font of this computer.
    pub stand_in: bool,
    /// All that looks another way now, before and after.
    pub touched: Area,
}

/// How the letters of a block look, one piece after the other: what a change starts from.
#[must_use]
pub fn pieces(layout: &Layout, block: &Block) -> Vec<Piece> {
    let mut out: Vec<Piece> = Vec::new();
    let marks = Marks::of(layout, block);
    // In a list a line's end begins the next item, one with this sign stays in it.
    let new_line = if lists(block) { "\u{2028}" } else { "\n" };
    let mut push = |text: &str, look: Type, under: bool| match out.last_mut() {
        Some(last) if last.look == look && last.under == under => last.text.push_str(text),
        _ => out.push(Piece { text: text.to_owned(), look, under }),
    };
    let mut cut = false;
    let mut first = true;
    for (li, line) in block.lines.iter().enumerate() {
        for (wi, word) in line.words.iter().enumerate() {
            let under = marks.under(li, wi);
            if !first && !word.close && !cut {
                push(if wi == 0 && ended(block, li - 1) { new_line } else { " " }, look(layout, &word.letters[0]), under && wi > 0 && marks.under(li, wi - 1));
            }
            let many = word.letters.len();
            for (i, letter) in word.letters.iter().enumerate() {
                if !(word.cut && i + 1 == many) {
                    push(&letter.text, look(layout, letter), under);
                }
            }
            (cut, first) = (word.cut, false);
        }
    }
    out
}

/// Whether a new line in the block begins another item of a list.
fn lists(block: &Block) -> bool {
    block.kind == Kind::Item && !block.marker.is_empty()
}

fn line_end(c: char) -> bool {
    matches!(c, '\n' | '\u{2028}')
}

/// How a letter looks.
#[must_use]
pub fn look(layout: &Layout, letter: &Letter) -> Type {
    looks(layout, letter.glyphs[0], letter.size)
}

/// From here on letters lean on purpose.
const LEANS: f64 = 0.1;
/// How far letters of a font that has no italic lean, and the pen around those of one that has no bold, in ems.
const LEAN: f64 = 0.21;
const THICK: f64 = 0.03;

fn looks(layout: &Layout, glyph: usize, size: f64) -> Type {
    let t = &layout.trace;
    let glyph = &t.glyphs[glyph];
    let used = &t.fonts[glyph.font];
    Type {
        font: used.resource.id().map_or(0, |id| id.0),
        family: crate::near::family(&used.font),
        bold: used.font.face.bold || t.shows[glyph.show].thick(),
        italic: used.font.face.italic || glyph.lean() > LEANS,
        size: (size * 100.0).round() / 100.0,
        rgb: t.shows[glyph.show].ink.rgb,
    }
}

/// What a word of the new text is set from.
#[derive(Clone)]
enum Part {
    /// A letter of the page, by line, word and place.
    Old(usize, usize, usize),
    New { text: String, ink: usize },
}

#[derive(Clone)]
struct Token {
    text: String,
    parts: Vec<Part>,
    /// The first of its letters in the text.
    from: usize,
    close: bool,
    /// How many lines the person ended before it.
    fresh: usize,
    /// It begins another item of the list.
    item: bool,
    under: bool,
    /// The word of the page it still is.
    same: Option<(usize, usize)>,
}

/// A part of a word with its place from the word's start.
struct Laid {
    x: f64,
    part: LaidPart,
}

enum LaidPart {
    Old(usize, usize, usize),
    New(Made, usize),
}

struct Set1 {
    parts: Vec<Laid>,
    wide: f64,
}

struct Mark {
    shape: usize,
    part: usize,
    /// The words it covers, by line.
    words: HashSet<(usize, usize)>,
    /// It is a line under or through them.
    thin: bool,
    /// From the baseline to its bottom and top.
    low: f64,
    high: f64,
    /// How far it starts before the first word and ends behind the last.
    before: f64,
    over: f64,
    /// The first and last letter over a line that is under a part of one word, like the number of a note.
    bit: Option<(usize, usize)>,
}

/// Lines and boxes that go with words: under, through or behind them.
struct Marks {
    all: Vec<Mark>,
    thin: HashSet<(usize, usize)>,
}

impl Marks {
    fn of(layout: &Layout, block: &Block) -> Self {
        let turn = (block.turn.0, -block.turn.1);
        let mut out = Self { all: Vec::new(), thin: HashSet::new() };
        for (si, shape) in layout.trace.shapes.iter().enumerate().filter(|(_, s)| !s.curved || s.soft) {
            for (pi, part) in shape.parts.iter().enumerate() {
                let p = page_box(turn, *part);
                for (li, line) in block.lines.iter().enumerate() {
                    let size = line.size;
                    let (low, high) = (p[1] - line.y, p[3] - line.y);
                    let thin = !shape.curved && high - low < 0.2 * size && low > -0.4 * size && high < 0.6 * size;
                    let behind = shape.fill.is_some() && shape.stroke.is_none() && low > -0.7 * size && low < 0.05 * size && high > 0.5 * size && high < 1.5 * size
                        // The whole width of the block or more is its background and no highlight.
                        && (p[0] > line.x0 + 0.6 * size || p[2] < line.x1 - 0.6 * size || (p[0] > line.x0 - 0.25 * size && p[2] < line.x1 + 0.6 * size));
                    // A space at the end has the colour behind it too.
                    let end = if thin { 0.35 } else { 0.6 };
                    if !(thin || behind) || p[0] < line.x0 - 0.35 * size || p[2] > line.x1 + end * size || p[2] - p[0] < 0.3 * size {
                        continue;
                    }
                    let covered: Vec<usize> = (0..line.words.len())
                        .filter(|&w| {
                            let (a, z) = (line.words[w].x0(), line.words[w].x1());
                            p[2].min(z) - p[0].max(a) > 0.55 * (z - a)
                        })
                        .collect();
                    let (Some(&a), Some(&z)) = (covered.first(), covered.last()) else {
                        let bit = |(w, word): (usize, &Word)| {
                            let on = |l: &&crate::edit::layout::Letter| p[2].min(l.x1) - p[0].max(l.x0) > 0.55 * (l.x1 - l.x0);
                            Some((w, word.letters.iter().position(|l| on(&l))?, word.letters.iter().rposition(|l| on(&l))?))
                        };
                        let Some((w, first, last)) = line.words.iter().enumerate().find_map(bit).filter(|_| thin) else { continue };
                        let letters = &line.words[w].letters;
                        let (before, over) = (letters[first].x0 - p[0], p[2] - letters[last].x1);
                        out.all.push(Mark { shape: si, part: pi, words: HashSet::from([(li, w)]), thin, low, high, before, over, bit: Some((first, last)) });
                        break;
                    };
                    let ends = [line.words[a].x0(), line.words[z].x0()].into_iter().fold(f64::MAX, f64::min) - p[0];
                    let over = p[2] - [line.words[a].x1(), line.words[z].x1()].into_iter().fold(f64::MIN, f64::max);
                    // In the colour of what is all around it, it is a part of that.
                    let around = |o: &crate::edit::trace::Shape| o.fill == shape.fill && o.area[0] < part[0] - 1.0 && o.area[1] < part[1] - 1.0 && o.area[2] > part[2] + 1.0 && o.area[3] > part[3] + 1.0;
                    if behind && layout.trace.shapes.iter().enumerate().any(|(i, o)| i != si && around(o)) {
                        continue;
                    }
                    if thin {
                        out.thin.extend(covered.iter().map(|&w| (li, w)));
                    }
                    out.all.push(Mark { shape: si, part: pi, words: covered.into_iter().map(|w| (li, w)).collect(), thin, low, high, before: ends, over, bit: None });
                    break;
                }
            }
        }
        out
    }

    fn under(&self, line: usize, word: usize) -> bool {
        self.thin.contains(&(line, word))
    }
}

/// Where a line of the new text goes.
struct Row {
    y: f64,
    /// Another item of the list begins here.
    item: bool,
    /// Tokens with where they start.
    words: Vec<(usize, f64)>,
}

struct Setter<'a> {
    layout: &'a Layout,
    block: &'a Block,
    inks: Vec<Ink>,
    tokens: Vec<Token>,
    done: Vec<Set1>,
    /// The words of the page with a line under them.
    thin: HashSet<(usize, usize)>,
    /// The spaces between words and around them, by the place of the first.
    blanks: Vec<(usize, String)>,
    /// The empty lines at the end: whether each is an item of the list.
    tail: Vec<bool>,
    /// The numbers of the new items of a list, and those of the items below, which count on from them.
    numbers: Vec<Vec<Made>>,
    below: Vec<(usize, Vec<Made>)>,
}

fn letters_equal(a: &Type, b: &Type) -> bool {
    a.font == b.font && a.bold == b.bold && a.italic == b.italic && (a.size - b.size).abs() < 0.02 && a.rgb == b.rgb && (a.font != 0 || a.family == b.family)
}

/// The longest run of words both have in order, by their place in each.
fn kept(a: &[(String, bool)], b: &[(String, bool)], same: impl Fn(usize, usize) -> bool) -> Vec<(usize, usize)> {
    let head = (0..a.len().min(b.len())).take_while(|&i| same(i, i)).count();
    let tail = (0..a.len().min(b.len()) - head).take_while(|&i| same(a.len() - 1 - i, b.len() - 1 - i)).count();
    let (n, m) = (a.len() - head - tail, b.len() - head - tail);
    let mut out: Vec<(usize, usize)> = (0..head).map(|i| (i, i)).collect();
    if n > 0 && m > 0 && n * m < 4_000_000 {
        let mut best = vec![0u32; (n + 1) * (m + 1)];
        let at = |i: usize, j: usize| i * (m + 1) + j;
        for i in (0..n).rev() {
            for j in (0..m).rev() {
                best[at(i, j)] = if same(head + i, head + j) { best[at(i + 1, j + 1)] + 1 } else { best[at(i + 1, j)].max(best[at(i, j + 1)]) };
            }
        }
        let (mut i, mut j) = (0, 0);
        while i < n && j < m {
            if same(head + i, head + j) && best[at(i, j)] == best[at(i + 1, j + 1)] + 1 {
                out.push((head + i, head + j));
                (i, j) = (i + 1, j + 1);
            } else if best[at(i + 1, j)] >= best[at(i, j + 1)] {
                i += 1;
            } else {
                j += 1;
            }
        }
    }
    out.extend((0..tail).rev().map(|i| (a.len() - 1 - i, b.len() - 1 - i)));
    out
}

/// Gives block `index` of the page the words of `new`, as part of the document's edit under way: the caller commits.
///
/// # Errors
/// [`Refused`], with nothing changed once the caller rolls back.
pub fn change(doc: &mut Doc, layout: &Layout, index: usize, new: &[Piece]) -> Result<Done, Refused> {
    let block = layout.blocks.get(index).ok_or(Refused::Unknown)?;
    let mut setter = Setter { layout, block, inks: Vec::new(), tokens: Vec::new(), done: Vec::new(), thin: Marks::of(layout, block).thin, blanks: Vec::new(), tail: Vec::new(), numbers: Vec::new(), below: Vec::new() };
    setter.read(new);
    setter.make(doc)?;
    setter.leaders();
    setter.set(doc)
}

/// Takes a block off the page.
///
/// # Errors
/// [`Refused`].
pub fn remove(doc: &mut Doc, layout: &Layout, index: usize) -> Result<Done, Refused> {
    let block = layout.blocks.get(index).ok_or(Refused::Unknown)?;
    let mut changes = Changes::default();
    changes.gone.extend(block.lines.iter().flat_map(|l| &l.words).flat_map(|w| &w.letters).flat_map(|l| l.glyphs.iter().copied()));
    changes.gone.extend(block.marker.iter().copied());
    changes.gone.extend(blanks(&layout.trace).filter(|g| spaced(&layout.trace, block, *g)));
    let mut by_shape: HashMap<usize, HashSet<usize>> = HashMap::new();
    for Mark { shape, part, .. } in Marks::of(layout, block).all {
        by_shape.entry(shape).or_default().insert(part);
    }
    for (shape, gone) in by_shape {
        let areas = layout.trace.shapes[shape].parts.iter().enumerate().filter(|(i, _)| !gone.contains(i)).map(|(_, a)| *a).collect();
        changes.bars.push(Bars { shape, areas });
    }
    write(doc, &layout.trace, &changes).map_err(Refused::Failed)?;
    Ok(Done { area: block.area(), touched: block.area(), ..Done::default() })
}

/// A sign that stands behind a word.
fn ends(c: char) -> bool {
    matches!(c, '\u{964}' | '\u{965}' | '.' | ',' | ';' | ':' | '!' | '?' | '%' | ')' | ']' | '}' | '\u{201d}' | '\u{2019}' | '\u{bb}' | '\u{60c}' | '\u{61f}' | '\u{6d4}')
}

impl Setter<'_> {
    fn ink(&mut self, look: &Type) -> usize {
        if let Some(i) = self.inks.iter().position(|i| letters_equal(&i.look, look)) {
            return i;
        }
        let t = &self.layout.trace;
        let own = |f: &crate::edit::trace::Used| f.resource.id().is_some_and(|id| id.0 == look.font);
        let mut font = t.fonts.iter().position(|f| look.font != 0 && own(f));
        // Another weight or slant of the same family, where the page has it.
        if let Some(f) = font.map(|i| &t.fonts[i].font).filter(|f| f.face.bold != look.bold || f.face.italic != look.italic) {
            let like = |o: &crate::edit::trace::Used| {
                let face = &o.font.face;
                face.family == f.face.family && face.bold == look.bold && face.italic == look.italic
            };
            // Else its own letters lean, or get a pen around them, when no nearer font has what is asked for.
            let shown = t.glyphs.iter().enumerate().filter(|(_, g)| Some(g.font) == font).any(|(i, _)| letters_equal(&Type { rgb: look.rgb, ..looks(self.layout, i, look.size) }, look));
            let fakes = !f.face.bold && !f.face.italic && font.is_some_and(|i| self.layout.old[i].is_some() || matches!(crate::faces::stand_in(f), crate::faces::StandIn::Installed(n) if !n.eq_ignore_ascii_case(&f.face.family)));
            if !shown {
                font = t.fonts.iter().position(like).or(font.filter(|_| fakes));
            }
        }
        self.inks.push(Ink { look: look.clone(), font, other: false });
        self.inks.len() - 1
    }

    /// Parts the new text into words, and finds the words of the page among them.
    fn read(&mut self, new: &[Piece]) {
        struct Char {
            c: String,
            ink: usize,
            under: bool,
        }
        use unicode_segmentation::UnicodeSegmentation;
        let mut all: Vec<Char> = Vec::new();
        for piece in new {
            let ink = self.ink(&piece.look);
            all.extend(piece.text.graphemes(true).map(|c| Char { c: c.to_owned(), ink, under: piece.under }));
        }
        let mut tokens: Vec<Token> = Vec::new();
        let mut inks: Vec<Vec<(String, usize)>> = Vec::new();
        let mut at = 0;
        let (mut apart, mut fresh, mut item) = (true, 0, false);
        let lists = lists(self.block);
        for Char { c, ink, under } in all {
            let from = at;
            at += c.chars().count();
            if c.trim().is_empty() {
                fresh += c.matches(line_end).count();
                item |= lists && c.contains('\n');
                match self.blanks.last_mut() {
                    Some((start, held)) if *start + held.chars().count() == from => held.push_str(&c),
                    _ => self.blanks.push((from, c)),
                }
                apart = true;
                continue;
            }
            let wide = |t: &str| t.chars().any(ideograph);
            let sign = c.chars().all(|c| !c.is_alphanumeric());
            let close = !apart && !sign && tokens.last().is_some_and(|t| wide(&c) || t.text.graphemes(true).next_back().is_some_and(wide));
            if apart || close || tokens.is_empty() {
                tokens.push(Token { text: String::new(), parts: Vec::new(), from, close, fresh, item, under, same: None });
                inks.push(Vec::new());
                (apart, fresh, item) = (false, 0, false);
            }
            if let (Some(t), Some(i)) = (tokens.last_mut(), inks.last_mut()) {
                t.text.push_str(&c);
                i.push((c, ink));
            }
        }
        // Lines that wait for their first word.
        if !tokens.is_empty() && apart && let Some((_, blank)) = self.blanks.last() {
            self.tail = blank.chars().filter(|c| line_end(*c)).map(|c| lists && c == '\n').collect();
        }
        // The page's own words, with those that a line's end cut in one.
        let mut old: Vec<(String, Vec<Part>, bool)> = Vec::new();
        let mut open = false;
        for (li, line) in self.block.lines.iter().enumerate() {
            for (wi, word) in line.words.iter().enumerate() {
                let many = word.letters.len() - usize::from(word.cut);
                let parts = (0..many).map(|i| Part::Old(li, wi, i));
                let text: String = word.letters[..many].iter().map(|l| l.text.as_str()).collect();
                match old.last_mut().filter(|_| open) {
                    Some(last) => {
                        last.0.push_str(&text);
                        last.1.extend(parts);
                    }
                    None => old.push((text, parts.collect(), word.close)),
                }
                open = word.cut || (wi + 1 == line.words.len() && self.open(li));
            }
        }
        let layout = self.layout;
        let block = self.block;
        let letter = |p: &Part| match p {
            Part::Old(l, w, i) => Some(&block.lines[*l].words[*w].letters[*i]),
            Part::New { .. } => None,
        };
        let looks: Vec<Vec<usize>> = old.iter().map(|(_, parts, _)| parts.iter().filter_map(letter).map(|l| self.ink(&look(layout, l))).collect()).collect();
        // One ink for each letter of a word, a letter that says more than one thing counted for each.
        let spread = |i: usize| -> Vec<usize> { old[i].1.iter().filter_map(letter).zip(&looks[i]).flat_map(|(l, k)| l.text.chars().map(|_| *k)).collect() };
        let spreads: Vec<Vec<usize>> = (0..old.len()).map(spread).collect();
        let wanted: Vec<Vec<usize>> = inks.iter().map(|t| t.iter().flat_map(|(c, k)| c.chars().map(|_| *k)).collect()).collect();
        let alike = |i: usize, j: usize| old[i].0 == tokens[j].text && spreads[i] == wanted[j];
        let names = |t: &[(String, Vec<Part>, bool)]| t.iter().map(|t| (t.0.clone(), t.2)).collect::<Vec<_>>();
        let new_names: Vec<(String, bool)> = tokens.iter().map(|t| (t.text.clone(), t.close)).collect();
        let pairs = kept(&names(&old), &new_names, alike);
        let mut from: HashMap<usize, usize> = pairs.iter().map(|(i, j)| (*j, *i)).collect();
        // Between two kept words, one that was changed starts from the one it was.
        let mut last = (0usize, 0usize);
        let mut near: HashMap<usize, usize> = HashMap::new();
        let mut rest: HashMap<usize, usize> = HashMap::new();
        // How many of a word's letters have a place.
        let mut used: HashMap<usize, usize> = HashMap::new();
        for (i, j) in pairs.iter().copied().chain([(old.len(), tokens.len())]) {
            for k in 0..(i - last.0).min(j - last.1) {
                near.insert(last.1 + k, last.0 + k);
            }
            // The words after them may be what follows in the last one, taken apart.
            if i > last.0 {
                rest.extend((last.1 + (i - last.0)..j).map(|k| (k, i - 1)));
            }
            last = (i + 1, j + 1);
        }
        for j in 0..tokens.len() {
            if let Some(i) = from.remove(&j) {
                tokens[j].parts = old[i].1.clone();
                tokens[j].same = old[i].1.first().and_then(|p| if let Part::Old(l, w, _) = p { Some((*l, *w)) } else { None });
                continue;
            }
            let wanted = &inks[j];
            let make = |range: std::ops::Range<usize>| {
                let mut out: Vec<Part> = Vec::new();
                for (c, ink) in &wanted[range] {
                    match out.last_mut() {
                        Some(Part::New { text, ink: i }) if i == ink => text.push_str(c),
                        _ => out.push(Part::New { text: c.clone(), ink: *ink }),
                    }
                }
                out
            };
            let joins = tokens[j].text.chars().any(right_to_left);
            let (mut head, mut tail) = (Vec::new(), Vec::new());
            let (mut a, mut z) = (0, wanted.len());
            if let Some(&of) = near.get(&j).or_else(|| rest.get(&j)).filter(|_| !joins) {
                let parts = &old[of].1;
                // Its letters from one end on, as many as make up the same syllables.
                let fits = |some: &[Part], k: usize, back: bool| {
                    let letters: Vec<&Letter> = some.iter().map(letter).collect::<Option<_>>()?;
                    let text: String = letters.iter().map(|l| l.text.as_str()).collect();
                    let n = text.graphemes(true).count();
                    let range = if back { k.checked_sub(n)?..k } else { k..k + n };
                    let there = wanted.get(range.clone())?;
                    let own = self.inks.iter().position(|i| letters_equal(&i.look, &look(layout, letters[0])))?;
                    let same = letters.iter().all(|l| letters_equal(&self.inks[own].look, &look(layout, l)));
                    (same && there.iter().all(|w| w.1 == own) && there.iter().map(|w| w.0.as_str()).collect::<String>() == text).then_some(range)
                };
                const MOST: usize = 4;
                let mut i = used.get(&of).copied().unwrap_or(0);
                while let Some((n, range)) = (1..=MOST.min(parts.len() - i)).find_map(|n| Some((n, fits(&parts[i..i + n], a, false)?))) {
                    a = range.end;
                    head.extend_from_slice(&parts[i..i + n]);
                    i += n;
                }
                let mut e = parts.len();
                while let Some((n, range)) = (1..=MOST.min(e - i)).find_map(|n| Some((n, fits(&parts[e - n..e], z, true).filter(|r| r.start >= a)?))) {
                    z = range.start;
                    tail.extend(parts[e - n..e].iter().rev().cloned());
                    e -= n;
                }
                if near.contains_key(&j) || a >= z {
                    used.insert(of, if tail.is_empty() { i } else { parts.len() });
                } else {
                    (head, tail, a, z) = (Vec::new(), Vec::new(), 0, wanted.len());
                }
            }
            head.extend(make(a..z));
            head.extend(tail.into_iter().rev());
            tokens[j].parts = head;
        }
        self.tokens = tokens;
    }

    /// The last word of a line goes on in the next one: a line's end cut it, or it has a hyphen of its own there.
    fn open(&self, line: usize) -> bool {
        let lines = &self.block.lines;
        let Some(word) = lines[line].words.last() else { return false };
        word.cut || (lines.get(line + 1).is_some_and(|l| l.words[0].close) && word.text().ends_with(crate::edit::layout::hyphen))
    }

    fn letter(&self, (l, w, i): (usize, usize, usize)) -> &Letter {
        &self.block.lines[l].words[w].letters[i]
    }

    /// The operators that draw the letter with `glyph`: more than one when it is drawn again over itself.
    fn layers(&self, glyph: usize) -> Vec<usize> {
        let glyphs = &self.layout.trace.glyphs;
        let me = &glyphs[glyph];
        let mut out = vec![me.show];
        let letter = self.block.lines.iter().flat_map(|l| &l.words).flat_map(|w| &w.letters).find(|l| l.glyphs.contains(&glyph));
        for g in letter.into_iter().flat_map(|l| &l.glyphs).map(|g| &glyphs[*g]) {
            if g.code == me.code && g.font == me.font && (g.m[4] - me.m[4]).hypot(g.m[5] - me.m[5]) < 0.02 * me.size() && !out.contains(&g.show) {
                out.push(g.show);
            }
        }
        out.sort_unstable();
        out
    }

    /// Text in another script than the letters it was typed beside comes from the font that the page has for that script.
    fn kindred(&mut self) {
        let layout = self.layout;
        let t = &layout.trace;
        let script = |c: char| match c {
            _ if ideograph(c) => 1,
            '\u{ac00}'..='\u{d7a3}' => 2,
            '\u{900}'..='\u{97f}' => 3,
            _ if right_to_left(c) => 4,
            _ if c.is_ascii_alphabetic() => 5,
            _ => 0,
        };
        let of = |text: &str| text.chars().map(script).find(|s| *s > 0);
        let mut new: Vec<(usize, u8)> = Vec::new();
        for part in self.tokens.iter().flat_map(|t| &t.parts) {
            if let Part::New { text, ink } = part
                && let Some(s) = of(text)
                && !new.contains(&(*ink, s))
            {
                new.push((*ink, s));
            }
        }
        for (ink, s) in new {
            let look = self.inks[ink].look.clone();
            let Some(font) = self.inks[ink].font else { continue };
            let letters = |blocks: &[Block]| -> Vec<(usize, f64)> { blocks.iter().flat_map(|b| &b.lines).flat_map(|l| l.letters()).filter(|l| of(&l.text) == Some(s)).map(|l| (l.glyphs[0], l.size)).collect() };
            let mut all = letters(std::slice::from_ref(self.block));
            let here = all.len() > 3;
            if !here {
                all = letters(&layout.blocks);
            }
            if all.is_empty() || all.iter().any(|(g, _)| t.glyphs[*g].font == font) {
                continue;
            }
            let mut many: HashMap<usize, usize> = HashMap::new();
            for (g, _) in all.iter().filter(|(g, _)| t.fonts[t.glyphs[*g].font].font.face.bold == look.bold) {
                *many.entry(t.glyphs[*g].font).or_default() += 1;
            }
            let Some((best, _)) = many.into_iter().max_by_key(|m| (m.1, std::cmp::Reverse(m.0))) else { continue };
            let Some((g, size)) = all.iter().find(|(g, _)| t.glyphs[*g].font == best) else { continue };
            // Fonts of two scripts look alike at different sizes: as large as the page sets the one beside the other.
            let usual = |font: usize| {
                let mut all: Vec<f64> = layout.blocks.iter().flat_map(|b| &b.lines).flat_map(|l| l.letters()).filter(|l| t.glyphs[l.glyphs[0]].font == font).map(|l| l.size).collect();
                all.sort_by(f64::total_cmp);
                all.get(all.len() / 2).copied()
            };
            let scale = if let (Some(a), Some(b)) = (usual(best), usual(font)) { (a / b).clamp(0.6, 1.6) } else { 1.0 };
            let other = Type { rgb: look.rgb, size: if here { *size } else { (look.size * scale * 100.0).round() / 100.0 }, ..looks(layout, *g, *size) };
            let other = self.ink(&other);
            for part in self.tokens.iter_mut().flat_map(|t| &mut t.parts) {
                if let Part::New { text, ink: mine } = part
                    && *mine == ink && of(text) == Some(s)
                {
                    *mine = other;
                }
            }
        }
    }

    /// Words typed one after the other look like one font: when the file has no letters for some of them, all of them come
    /// from this computer. In a long text a rare letter changes its own word alone.
    fn alike(&mut self, doc: &Doc, case: &mut Case) {
        const FEW: usize = 12;
        let new = |t: &Token| match t.parts.as_slice() {
            [Part::New { ink, .. }] => Some(*ink),
            _ => None,
        };
        let mut from = 0;
        while from < self.tokens.len() {
            let Some(ink) = new(&self.tokens[from]) else {
                from += 1;
                continue;
            };
            let to = from + self.tokens[from..].iter().take_while(|t| new(t) == Some(ink)).count();
            let look = self.inks[ink].clone();
            let short = self.tokens[from..to].iter().filter(|t| case.lacks(doc, &t.text, &look)).count();
            if short > 0 && short < to - from && (to - from <= FEW || short * 4 >= to - from) {
                self.inks.push(Ink { other: true, ..look });
                let other = self.inks.len() - 1;
                for part in self.tokens[from..to].iter_mut().filter(|t| t.text.chars().any(char::is_alphanumeric)).flat_map(|t| &mut t.parts) {
                    if let Part::New { ink, .. } = part {
                        *ink = other;
                    }
                }
            }
            from = to;
        }
    }

    /// Lays each word out from its own start.
    fn make(&mut self, doc: &mut Doc) -> Result<(), Refused> {
        let mut case = Case::new(doc, self.layout);
        self.kindred();
        self.alike(doc, &mut case);
        let mut tracks: HashMap<usize, f64> = HashMap::new();
        let words: Vec<(String, Ink)> = self.tokens.iter().flat_map(|t| &t.parts).filter_map(|p| if let Part::New { text, ink } = p { Some((text.clone(), self.inks[*ink].clone())) } else { None }).collect();
        case.prepare(doc, &words).map_err(Refused::Letters)?;
        for token in &self.tokens {
            let mut x = 0.0;
            let mut parts: Vec<Laid> = Vec::new();
            let mut before: Option<(usize, usize, usize)> = None;
            let mut hang: f64 = 0.0;
            for part in &token.parts {
                match part {
                    Part::Old(l, w, i) => {
                        let me = self.letter((*l, *w, *i));
                        if let Some(b) = before {
                            // As far from the letter before it as on the page.
                            let was = self.letter(b);
                            let next = b.0 == *l && b.1 == *w && b.2 + 1 == *i;
                            x = if next && !right_to_left_word(&self.block.lines[*l].words[*w]) { x - (was.x1 - was.x0) + (me.x0 - was.x0) } else { x };
                        }
                        parts.push(Laid { x, part: LaidPart::Old(*l, *w, *i) });
                        x += me.x1 - me.x0;
                        before = Some((*l, *w, *i));
                    }
                    Part::New { text, ink } => {
                        let made = case.make(doc, text, &self.inks[*ink]).map_err(Refused::Letters)?;
                        let size = self.inks[*ink].look.size;
                        let track = self.track(*ink);
                        let mut start = x;
                        let whole = made.len() == 1;
                        for mut m in made {
                            let track = if m.stand_in {
                                let wanted = track + case.apart(&self.inks[*ink], text) * size;
                                tracks.entry(*ink).or_insert_with(|| self.beside(doc, &mut case, *ink, wanted)).max(-0.05 * size)
                            } else {
                                track
                            };
                            if whole && m.stand_in {
                                m.spread(track / size);
                            }
                            let wide = m.wide * size;
                            // The letters of a word that needs two fonts all count from where it starts.
                            start = if m.stand_in && wide == 0.0 { start } else { x };
                            parts.push(Laid { x: start, part: LaidPart::New(m, *ink) });
                            x += if wide > 0.0 { wide + track } else { 0.0 };
                        }
                        before = None;
                    }
                }
                hang = hang.max(x);
            }
            if token.text.chars().any(right_to_left) && token.same.is_some_and(|(l, w)| token.parts.len() == self.block.lines[l].words[w].letters.len()) {
                // A word that reads from right to left keeps the places its letters have.
                if let Some((l, w)) = token.same {
                    let word = &self.block.lines[l].words[w];
                    let start = word.x0();
                    parts = (0..word.letters.len()).map(|i| Laid { x: word.letters[i].x0 - start, part: LaidPart::Old(l, w, i) }).collect();
                    hang = word.x1() - start;
                }
            }
            self.done.push(Set1 { parts, wide: hang });
        }
        self.count(doc, &mut case)
    }

    /// A row of dots that leads to a number gives way to new words, so that the number stays where it is.
    fn leaders(&mut self) {
        const LEAST: usize = 3;
        let dots = |t: &Token| !t.text.is_empty() && t.text.chars().all(|c| matches!(c, '.' | '\u{2026}' | '_' | '\u{b7}'));
        let [line] = self.block.lines.as_slice() else { return };
        let many: usize = self.tokens.iter().filter(|t| dots(t)).map(|t| t.parts.len()).sum();
        if many < 2 * LEAST || self.tokens.iter().any(|t| t.fresh > 0) || self.tokens.iter().all(|t| t.same.is_some()) {
            return;
        }
        let space = self.space(0);
        let full = |me: &Self| (0..me.tokens.len()).map(|j| me.done[j].wide + if j > 0 { me.gap(j, space) } else { 0.0 }).sum::<f64>();
        let room = line.x1 - line.x0;
        for _ in LEAST..many {
            if full(self) <= room {
                break;
            }
            let Some(j) = self.tokens.iter().rposition(dots) else { break };
            if self.done[j].parts.len() > 1 {
                if let Some(last) = self.done[j].parts.pop() {
                    self.done[j].wide = last.x;
                    self.tokens[j].parts.pop();
                    self.tokens[j].same = None;
                }
            } else {
                self.tokens.remove(j);
                self.done.remove(j);
            }
        }
        let over = full(self) - room;
        if let Some(j) = self.tokens.iter().rposition(dots).filter(|j| j + 1 < self.tokens.len() && over < 0.0) {
            self.done[j].wide -= over;
        }
    }

    /// The space that letters of an ink are set apart by.
    fn track(&self, ink: usize) -> f64 {
        let t = &self.layout.trace;
        let look = &self.inks[ink].look;
        let mine = |g: usize| t.fonts[t.glyphs[g].font].resource.id().is_some_and(|id| id.0 == look.font);
        // What the page shows between them counts, however it is written.
        let pairs = self.block.lines.iter().flat_map(|l| &l.words).flat_map(|w| w.letters.windows(2));
        let mut gaps: Vec<f64> = pairs
            .filter(|p| p.iter().all(|l| l.glyphs.len() == 1 && mine(l.glyphs[0]) && l.text.chars().all(|c| c.is_alphabetic() && !syllabic(c) && !right_to_left(c))))
            .map(|p| p[1].x0 - p[0].x1)
            .collect();
        if gaps.len() > 3 {
            gaps.sort_by(f64::total_cmp);
            return gaps[gaps.len() / 2];
        }
        let letters = self.block.lines.iter().flat_map(|l| &l.words).flat_map(|w| &w.letters);
        let mut all: Vec<f64> = letters
            .map(|l| &t.glyphs[l.glyphs[0]])
            .filter(|g| t.fonts[g.font].resource.id().is_some_and(|id| id.0 == look.font))
            .map(|g| {
                let s = &t.shows[g.show];
                let unit = if s.size.abs() > 0.0 { g.size() / s.size.abs() } else { 0.0 };
                s.letter * unit
            })
            // More than that is a way to go to the next place.
            .map(|t| if t.abs() < 0.4 * look.size { t } else { 0.0 })
            .collect();
        all.sort_by(f64::total_cmp);
        all.get(all.len() / 2).copied().unwrap_or(0.0)
    }

    /// The space between letters of this computer that makes them move the line on as those of the page do, `track` when
    /// that is about it. Some files say other widths than they use.
    fn beside(&self, doc: &Doc, case: &mut Case, ink: usize, track: f64) -> f64 {
        let t = &self.layout.trace;
        let ink = &self.inks[ink];
        let mine = |l: &Letter| ink.font.is_some_and(|f| l.glyphs.iter().all(|g| t.glyphs[*g].font == f)) && (l.size - ink.look.size).abs() < 0.05 * l.size;
        let mut all: Vec<(char, f64)> = Vec::new();
        let mut gaps: Vec<f64> = Vec::new();
        for pair in self.block.lines.iter().flat_map(|l| &l.words).flat_map(|w| w.letters.windows(2)) {
            let mut text = pair[0].text.chars();
            if let (Some(c), None) = (text.next(), text.next())
                && c.is_ascii_alphabetic() && pair.iter().all(mine)
            {
                all.push((c, (pair[1].x0 - pair[0].x0) / pair[0].size));
                gaps.push((pair[1].x0 - pair[0].x1) / pair[0].size);
            }
        }
        if all.len() < 4 {
            return track;
        }
        // Where the widths are true, all letters stand the same space apart.
        let middle = |of: &mut Vec<f64>| {
            of.sort_by(f64::total_cmp);
            of[of.len() / 2]
        };
        let usual = middle(&mut gaps);
        if middle(&mut gaps.iter().map(|g| (g - usual).abs()).collect()) < 0.03 {
            return track;
        }
        let mut letters: Vec<char> = all.iter().map(|a| a.0).collect();
        letters.sort_unstable();
        letters.dedup();
        let moves: HashMap<char, f64> = case.moves(doc, ink, &letters.into_iter().collect::<String>()).into_iter().collect();
        let mut off: Vec<f64> = all.iter().filter_map(|(c, w)| Some(w - moves.get(c)?)).collect();
        if off.is_empty() { track } else { middle(&mut off) * ink.look.size }
    }

    /// The gaps between the words of a line of the page, from left to right.
    fn gaps(&self, line: usize) -> Vec<f64> {
        let mut spans: Vec<(f64, f64)> = self.block.lines[line].words.iter().map(|w| (w.x0(), w.x1())).collect();
        spans.sort_by(|a, b| a.0.total_cmp(&b.0));
        spans.windows(2).map(|w| w[1].0 - w[0].1).filter(|g| *g > 0.0).collect()
    }

    /// The usual space between two words.
    fn space(&self, line: usize) -> f64 {
        let size = self.block.lines[line].size;
        let both = self.block.align == Align::Both;
        let last = self.block.lines.len() - 1;
        let font = {
            let first = &self.block.lines[line].words[0].letters[0];
            let font = &self.layout.trace.fonts[self.layout.trace.glyphs[first.glyphs[0]].font].font;
            font.width(' ').filter(|w| *w > 0.0).map(|w| w * size)
        };
        // Lines set to both sides have spaces of their own; the last one shows the usual.
        // A typewriter's space is as wide as its letters.
        let face = &self.layout.trace.fonts[self.layout.trace.glyphs[self.block.lines[line].words[0].letters[0].glyphs[0]].font].font;
        if !both && face.face.kind() == crate::encoding::Kind::Mono
            && let Some(step) = self.block.lines[line].words.iter().find(|w| w.letters.len() > 2).map(|w| w.letters[1].x0 - w.letters[0].x0)
            && (0.4..0.8).contains(&(step / size))
            && self.block.lines[line].words.iter().flat_map(|w| w.letters.windows(2)).all(|l| (l[1].x0 - l[0].x0 - step).abs() < 0.02 * size)
        {
            return step;
        }
        let mut all: Vec<f64> = if both { self.gaps(last) } else { (0..=last).flat_map(|l| self.gaps(l)).collect() };
        if both && let Some(font) = font {
            return font.clamp(0.16 * size, 0.45 * size);
        }
        all.sort_by(f64::total_cmp);
        all.get(all.len() / 2).copied().or(font).unwrap_or(0.26 * size).clamp(0.12 * size, 0.6 * size)
    }

    /// Breaks the text into lines from the first that changes, up to where it is as it was again.
    #[allow(clippy::too_many_lines)] // the rules of one line after the other
    fn rows(&self) -> (usize, Vec<Row>, Option<usize>) {
        let block = self.block;
        let lines = &block.lines;
        let n = lines.len();
        // Where each word of the page is among the tokens, and whether a line still has all of its words.
        let mut place: HashMap<(usize, usize), usize> = HashMap::new();
        for (j, t) in self.tokens.iter().enumerate() {
            if let Some(at) = t.same {
                place.insert(at, j);
            }
        }
        // Words a line's end cut are found by their first part.
        let whole = |l: usize| -> Option<(usize, usize)> {
            let first = usize::from(l > 0 && self.open(l - 1));
            if first == lines[l].words.len() {
                return None;
            }
            let start = *place.get(&(l, first))?;
            let all = (first..lines[l].words.len()).enumerate().all(|(k, w)| place.get(&(l, w)) == Some(&(start + k)) && !(k > 0 && self.tokens[start + k].fresh > 0) && self.lined(l, w, start + k));
            all.then_some((start, start + lines[l].words.len() - first))
        };
        // The first line that is not as it was.
        let mut first = 0;
        let mut next = 0;
        while first < n && !block.again {
            if first > 0 && lines[first].words.len() == 1 && self.open(first - 1) {
                // All of it is the end of the word above.
                first += 1;
                continue;
            }
            match whole(first) {
                Some((start, end)) if start == next && !self.tokens[start].item && self.tokens[start].fresh == self.breaks(first) => {
                    // The word cut at its end goes on in the next line, which must be sound too.
                    next = end;
                    first += 1;
                }
                _ => break,
            }
        }
        if first == n && next == self.tokens.len() {
            return (n, Vec::new(), None);
        }
        // Back over a line whose last word was cut into this one, and over one a word may go back to.
        while first > 0 && (first == n || self.open(first - 1)) {
            first -= 1;
            let start = usize::from(first > 0 && self.open(first - 1));
            next = lines[first].words.get(start).and_then(|_| place.get(&(first, start)).copied()).unwrap_or(next);
        }
        if first > 0 && next < self.tokens.len() && self.tokens[next].same.is_none() && self.tokens[next].fresh == 0 && self.breaks(first) == 0 {
            let was = &lines[first].words[0];
            if self.done[next].wide < was.x1() - was.x0() - 0.01
                && let Some(start) = whole(first - 1).map(|w| w.0)
            {
                (first, next) = (first - 1, start);
            }
        }
        // Some programs set the words of a full line closer than usual, others never do.
        let tight = if block.align == Align::Both {
            (0..n - 1)
                .filter_map(|l| {
                    let gaps = self.gaps(l);
                    #[allow(clippy::cast_precision_loss)]
                    (gaps.len() > 2).then(|| gaps.iter().sum::<f64>() / gaps.len() as f64 / self.space(l))
                })
                .fold(1.0, f64::min)
                .max(0.75)
        } else {
            1.0
        };
        let mut rows: Vec<Row> = Vec::new();
        let mut line = first;
        let mut sync = None;
        // From one line down to line `l`.
        let down = |l: usize| if l > 0 && l < n { lines[l - 1].y - lines[l].y } else { block.lead };
        let own = lines[0].size;
        let step = self.step();
        let mut above = if first > 0 { Some(lines[first - 1].y) } else { None };
        while next < self.tokens.len() {
            // As the page has it from here on?
            if let Some((l, 0)) = self.tokens[next].same
                && l > first && !block.again && !rows.is_empty() && !self.open(l - 1)
                && self.rest(l, next, &place)
            {
                sync = Some(l);
                break;
            }
            let item = self.tokens[next].item;
            let left = if item {
                lines[0].x0
            } else if line < n && !block.again && !block.back && matches!(block.align, Align::Left | Align::Both) { lines[line].x0 } else { block.left };
            let room = block.right - left;
            let space = self.space(line.min(n - 1));
            let least = tight * space;
            let mut row = vec![next];
            let mut wide = self.done[next].wide;
            next += 1;
            while next < self.tokens.len() && self.tokens[next].fresh == 0 {
                let gap = self.gap(next, least);
                if wide + gap + self.done[next].wide > room + 0.05 * lines[0].size {
                    break;
                }
                wide += gap + self.done[next].wide;
                row.push(next);
                next += 1;
            }
            // A sign that ends a sentence, with a space before it, does not begin a line.
            if row.len() > 1 && next < self.tokens.len() && self.tokens[next].fresh == 0 && self.tokens[next].text.chars().all(ends) {
                row.pop();
                next -= 1;
            }
            let last = next == self.tokens.len() || self.tokens[next].fresh > 0;
            // Larger letters take more room, smaller ones less.
            let most = row.iter().map(|&j| self.tall(j)).fold(0.0, f64::max);
            let more = if (most / own - 1.0).abs() > 0.03 { most / own } else { 1.0 };
            // Empty lines the person made before it.
            let ended = self.tokens[row[0]].fresh;
            let empty = u32::try_from(if above.is_some() { ended.saturating_sub(1) } else { ended }).map_or(0.0, f64::from) * block.lead;
            let y = above.map_or(lines[0].y - 0.75 * (more - 1.0) * own, |y| y - if item { step } else { down(line) } * more) - empty;
            above = Some(y);
            rows.push(Row { y, item, words: self.place(&row, left, room, space, last) });
            line += 1;
        }
        (first, rows, sync)
    }

    /// From the last line of an item of the list to the first of the next.
    fn step(&self) -> f64 {
        let (me, lead) = (self.block, self.block.lead);
        if !lists(me) {
            return lead;
        }
        let (top, bottom) = (me.lines[0].y, me.lines[me.lines.len() - 1].y);
        let beside = self.layout.blocks.iter().filter(|b| self.with(b));
        let steps = beside.map(|b| if b.lines[0].y < bottom { bottom - b.lines[0].y } else { b.lines[b.lines.len() - 1].y - top });
        steps.filter(|s| (0.8 * lead..3.0 * lead).contains(s)).reduce(f64::min).unwrap_or(lead)
    }

    /// Whether `b` is another item of this one's list.
    fn with(&self, b: &Block) -> bool {
        let me = self.block;
        !std::ptr::eq(b, me) && lists(b) && (b.turn.0 - me.turn.0).abs() + (b.turn.1 - me.turn.1).abs() < 0.01 && (b.lines[0].x0 - me.lines[0].x0).abs() < 0.6 * me.lines[0].size
    }

    /// Sets the numbers of new items, and those of the items below that count on.
    fn count(&mut self, doc: &mut Doc, case: &mut Case) -> Result<(), Refused> {
        let many = self.tokens.iter().filter(|t| t.item).count() + self.tail.iter().filter(|t| **t).count();
        let (layout, me) = (self.layout, self.block);
        if many == 0 {
            return Ok(());
        }
        let mut items: Vec<(usize, &Block)> = layout.blocks.iter().enumerate().filter(|(_, b)| self.with(b)).collect();
        items.sort_by(|a, b| b.1.lines[0].y.total_cmp(&a.1.lines[0].y));
        let at = items.partition_point(|(_, b)| b.lines[0].y > me.lines[0].y);
        let above = at.checked_sub(1).map(|i| items[i].1.sign.as_str());
        let mut made = |b: &Block, text: &str| {
            let look = looks(layout, b.marker[0], layout.trace.glyphs[b.marker[0]].size());
            let ink = self.ink(&look);
            case.make(doc, text, &self.inks[ink]).map_err(Refused::Letters)
        };
        let mut numbers = Vec::new();
        for k in 1..=many {
            let Some(text) = count::after(&me.sign, above, k) else { return Ok(()) };
            numbers.push(made(me, &text)?);
        }
        let mut last = (above, me.sign.as_str());
        let mut below = Vec::new();
        for (i, b) in &items[at..] {
            if count::after(last.1, last.0, 1).as_deref() != Some(b.sign.as_str()) {
                break;
            }
            last = (Some(last.1), &b.sign);
            let Some(text) = count::after(&b.sign, last.0, many) else { break };
            below.push((*i, made(b, &text)?));
        }
        (self.numbers, self.below) = (numbers, below);
        Ok(())
    }

    /// Puts the signs of a bullet or number, as `glyph` stands, moved by `by`.
    fn signs(&self, made: &[Made], glyph: usize, by: (f64, f64), changes: &mut Changes) {
        let g = &self.layout.trace.glyphs[glyph];
        let size = g.size();
        let (mut x, mut start) = (0.0, 0.0);
        for made in made {
            start = if made.stand_in && made.wide == 0.0 { start } else { x };
            let font = match &made.pen {
                Pen::Page(f) => &self.layout.trace.fonts[*f].font,
                Pen::Object(_, f) => f,
            };
            let (c, s) = self.block.turn;
            let puts = made.signs.iter().map(|sign| {
                let (px, py) = (start + sign.x * size, sign.y * size);
                let m = g.m;
                Put { code: sign.code, m: [m[0] * sign.scale, m[1] * sign.scale, m[2] * sign.scale, m[3] * sign.scale, m[4] + by.0 + px * c - py * s, m[5] + by.1 + px * s + py * c], wide: font.wide(sign.code) }
            });
            changes.sets.push(Set { show: g.show, pen: made.pen.clone(), puts: puts.collect(), rgb: None, thick: None, says: made.says.clone().filter(|s| !s.is_empty()) });
            x += made.wide * size;
        }
    }

    /// How the first letter of a token looks.
    fn first_look(&self, token: usize) -> Type {
        match self.tokens[token].parts.first() {
            Some(Part::Old(l, w, i)) => look(self.layout, self.letter((*l, *w, *i))),
            Some(Part::New { ink, .. }) => self.inks[*ink].look.clone(),
            None => Type::default(),
        }
    }

    /// The largest size of a token's letters.
    fn tall(&self, token: usize) -> f64 {
        let size = |p: &Part| match p {
            Part::Old(l, w, i) => self.letter((*l, *w, *i)).size,
            Part::New { ink, .. } => self.inks[*ink].look.size,
        };
        self.tokens[token].parts.iter().map(size).fold(0.0, f64::max)
    }

    /// The end of line `l`'s words when they stand from `at` on as they did.
    fn sound(&self, l: usize, at: usize, place: &HashMap<(usize, usize), usize>) -> Option<usize> {
        let words = &self.block.lines[l].words;
        let first = usize::from(l > 0 && self.open(l - 1));
        let fresh = |k: usize| if k == 0 && first == 0 { self.breaks(l) } else { 0 };
        let ok = (first..words.len()).enumerate().all(|(k, w)| place.get(&(l, w)) == Some(&(at + k)) && self.tokens[at + k].fresh == fresh(k) && self.lined(l, w, at + k) && !self.tokens[at + k].item);
        ok.then_some(at + words.len() - first)
    }

    /// Whether a word keeps the line under it, or stays without one.
    fn lined(&self, l: usize, w: usize, token: usize) -> bool {
        self.tokens[token].under == self.thin.contains(&(l, w))
    }

    /// The line ends that the page has before line `l`.
    fn breaks(&self, l: usize) -> usize {
        usize::from(l > 0 && ended(self.block, l - 1))
    }

    fn rest(&self, l: usize, at: usize, place: &HashMap<(usize, usize), usize>) -> bool {
        let mut at = at;
        for l in l..self.block.lines.len() {
            match self.sound(l, at, place) {
                Some(next) => at = next,
                None => return false,
            }
        }
        at == self.tokens.len()
    }

    /// The space before token `j` in a line where the usual one is `usual`: a wide one the page had there stays.
    fn gap(&self, j: usize, usual: f64) -> f64 {
        if self.tokens[j].close {
            return 0.0;
        }
        if self.block.align == Align::Both {
            return usual;
        }
        match (self.tokens[j - 1].same, self.tokens[j].same) {
            (Some((a, b)), Some((c, d))) if a == c && d == b + 1 => {
                let words = &self.block.lines[a].words;
                let gap = (words[d].x0() - words[b].x1()).max(words[b].x0() - words[d].x1());
                // Where the direction changes, the next word can stand behind others.
                let (from, to) = (words[b].x1().min(words[d].x1()), words[b].x0().max(words[d].x0()));
                let beside = !words.iter().any(|w| w.x0() > from - 0.01 && w.x1() < to + 0.01);
                if gap > 0.0 && beside { gap } else { usual }
            }
            _ => usual,
        }
    }

    /// The words of a line from left to right, each with the one whose space stands before it. Words that run the
    /// other way than the line stay together, in their own order.
    fn seen(&self, row: &[usize]) -> Vec<(usize, Option<usize>)> {
        let back = self.block.back;
        // Which way each word runs: a number goes with what is before it, a sign with what is on both sides.
        let strong = |j: usize| {
            let text = &self.tokens[j].text;
            if text.chars().any(right_to_left) { Some(true) } else { text.chars().any(char::is_alphabetic).then_some(false) }
        };
        let told: Vec<Option<bool>> = row.iter().map(|&j| strong(j)).collect();
        let way = |i: usize| {
            told[i].unwrap_or_else(|| {
                let before = told[..i].iter().rev().find_map(|t| *t);
                let after = told[i..].iter().find_map(|t| *t);
                let number = self.tokens[row[i]].text.chars().any(char::is_numeric);
                before.filter(|b| number && *b != back || Some(*b) == after).unwrap_or(back)
            })
        };
        let ways: Vec<(usize, bool)> = (0..row.len()).map(|i| (i, way(i))).collect();
        let mut out: Vec<(usize, Option<usize>)> = Vec::with_capacity(row.len());
        // Runs from left to right, and in each its words.
        let mut runs: Vec<Vec<usize>> = ways.chunk_by(|a, b| a.1 == b.1).map(|r| r.iter().map(|w| w.0).collect()).collect();
        if back {
            runs.reverse();
        }
        for mut run in runs {
            // The space between two runs stands before the first word of the later one.
            let first = run[0];
            let between = (!out.is_empty()).then_some(if back { first + run.len() } else { first });
            if ways[first].1 {
                run.reverse();
            }
            for (k, &i) in run.iter().enumerate() {
                let space = if k == 0 { between } else { Some(i.max(run[k - 1])) };
                out.push((i, space));
            }
        }
        out
    }

    /// Puts the words of one line in their places.
    fn place(&self, row: &[usize], left: f64, room: f64, space: f64, last: bool) -> Vec<(usize, f64)> {
        let gaps: Vec<f64> = row.iter().enumerate().map(|(i, &j)| if i == 0 { 0.0 } else { self.gap(j, space) }).collect();
        let words: f64 = row.iter().map(|&j| self.done[j].wide).sum();
        let open = gaps.iter().skip(1).filter(|g| **g > 0.0).count();
        let mut stretch = 1.0;
        let mut extra = 0.0;
        let free = room - words;
        let sum: f64 = gaps.iter().sum();
        let full = self.block.align == Align::Both && !last;
        if self.block.align == Align::Both && open > 0 && sum > 0.0 && (full || sum > free) {
            stretch = free / sum;
        } else if full && open == 0 && row.len() > 2 && free > 0.0 {
            // Signs without spaces share what is left.
            #[allow(clippy::cast_precision_loss)]
            let between = (row.len() - 1) as f64;
            extra = (free / between).min(0.3 * self.block.lines[0].size);
        }
        // So few words that the holes would show stay together.
        if stretch * space > 3.2 * self.block.lines[0].size {
            stretch = 1.0;
        }
        let wide = words + sum * stretch;
        let mut x = match self.block.align {
            Align::Both if self.block.back && !full => left + room - wide,
            Align::Left | Align::Both => left,
            Align::Center => left + (room - wide) / 2.0,
            Align::Right => left + room - wide,
        };
        let mut out = Vec::new();
        for (i, before) in self.seen(row).into_iter().enumerate() {
            x += before.1.map_or(0.0, |g| gaps[g] * stretch) + if i > 0 { extra } else { 0.0 };
            out.push((row[before.0], x));
            x += self.done[row[before.0]].wide;
        }
        out
    }

    #[allow(clippy::too_many_lines)] // from rows to the page's operators, step by step
    fn set(self, doc: &mut Doc) -> Result<Done, Refused> {
        let (first, rows, sync) = self.rows();
        let block = self.block;
        let lines = &block.lines;
        let n = lines.len();
        let size = lines[0].size;
        let mut changes = Changes::default();
        let end = sync.unwrap_or(n);
        // How much further down the lines behind the new ones go.
        let grow = match (rows.last(), sync) {
            (Some(last), Some(l)) => lines[l].y - (last.y - (lines[l - 1].y - lines[l].y)),
            _ => 0.0,
        };
        let grow = if grow.abs() < 1e-6 { 0.0 } else { grow };
        // What a wide word needs that no line has room for.
        let widest = rows.iter().flat_map(|r| &r.words).map(|(j, x)| x + self.done[*j].wide).fold(f64::MIN, f64::max);
        if widest > block.right + 0.5 * size && widest > lines.iter().map(|l| l.x1).fold(f64::MIN, f64::max) + 0.5 {
            return Err(Refused::Room);
        }
        let mut done = Done::default();
        let mut placed: HashMap<(usize, usize), (f64, f64, f64)> = HashMap::new();
        let mut stay: HashSet<(usize, usize, usize)> = HashSet::new();
        let mut frame = [f64::MAX, f64::MAX, f64::MIN, f64::MIN];
        let mut carets: Vec<(usize, f64, f64, f64)> = Vec::new();
        // The host of the letters that are new: the operator of a letter near them.
        let hosts: Vec<Option<usize>> = self.tokens.iter().map(|t| t.parts.iter().find_map(|p| if let Part::Old(l, w, i) = p { Some(self.letter((*l, *w, *i)).glyphs[0]) } else { None })).collect();
        let host = |j: usize, ink: usize| {
            let near = (0..self.tokens.len()).flat_map(|d| [j.checked_sub(d), Some(j + d)]).flatten().filter_map(|k| hosts.get(k).copied().flatten());
            let t = &self.layout.trace;
            let look = &self.inks[ink].look;
            let mut all = near.chain([lines[first.min(n - 1)].words[0].letters[0].glyphs[0]]);
            let fallback = all.clone().next();
            // One that looks the same draws in the same way.
            all.by_ref().take(200).find(|g| {
                let g = &t.glyphs[*g];
                t.fonts[g.font].resource.id().is_some_and(|id| id.0 == look.font) && t.shows[g.show].ink.rgb == look.rgb
            }).or(fallback).unwrap_or(0)
        };
        let (c, s) = block.turn;
        let spaces = self.spaces();
        let mut stand_in = false;
        let mut put_word = |j: usize, x: f64, y: f64, changes: &mut Changes, stay: &mut HashSet<(usize, usize, usize)>, carets: &mut Vec<(usize, f64, f64, f64)>| {
            let token = &self.tokens[j];
            let set = &self.done[j];
            let mut at = token.from;
            let back = token.text.chars().any(right_to_left);
            for laid in &set.parts {
                match &laid.part {
                    LaidPart::Old(l, w, i) => {
                        let letter = self.letter((*l, *w, *i));
                        let line = &lines[*l];
                        let (dx, dy) = (x + laid.x - letter.x0, y - line.y);
                        stay.insert((*l, *w, *i));
                        if dx.abs() > 1e-4 || dy.abs() > 1e-4 {
                            let by = (dx * c - dy * s, dx * s + dy * c);
                            changes.moved.extend(letter.glyphs.iter().map(|g| (*g, by)));
                        }
                        let count = letter.text.chars().count();
                        let wide = letter.x1 - letter.x0;
                        // Letters drawn as one share its width.
                        let parts = letter.text.graphemes_len();
                        for (k, before) in letter.text.places().into_iter().enumerate() {
                            #[allow(clippy::cast_precision_loss)]
                            let share = wide * k as f64 / parts as f64;
                            carets.push((at + before, x + laid.x + if back { wide - share } else { share }, y, letter.size));
                        }
                        at += count;
                    }
                    LaidPart::New(made, ink) => {
                        let look = &self.inks[*ink].look;
                        let glyph = &self.layout.trace.glyphs[host(j, *ink)];
                        let show = &self.layout.trace.shows[glyph.show];
                        let own = matches!(made.pen, Pen::Page(f) if f == show.font);
                        // The shape of the letters around, so a slant or a width that was put on them goes on.
                        let square = {
                            let long = glyph.size();
                            let k = look.size / long;
                            if own { [glyph.m[0] * k, glyph.m[1] * k, glyph.m[2] * k, glyph.m[3] * k] } else { [look.size * c, look.size * s, -look.size * s, look.size * c] }
                        };
                        let font = match &made.pen {
                            Pen::Page(f) => &self.layout.trace.fonts[*f].font,
                            Pen::Object(_, f) => f,
                        };
                        // A font with no italic of its own leans, one with no bold gets a pen around it.
                        let square = {
                            let lean = (square[0] * square[2] + square[1] * square[3]) / (square[0] * square[0] + square[1] * square[1]);
                            let more = match (look.italic && !font.face.italic, lean > LEANS) {
                                (true, false) => LEAN - lean,
                                (false, true) if !look.italic => -lean,
                                _ => 0.0,
                            };
                            [square[0], square[1], square[2] + more * square[0], square[3] + more * square[1]]
                        };
                        let bold = look.bold && !font.face.bold;
                        let thick = (bold != show.thick()).then_some(if bold { THICK * look.size } else { 0.0 });
                        let puts: Vec<Put> = made
                            .signs
                            .iter()
                            .map(|sign| {
                                let (px, py) = (x + laid.x + sign.x * look.size, y + sign.y * look.size);
                                let m = square.map(|v| v * sign.scale);
                                Put { code: sign.code, m: [m[0], m[1], m[2], m[3], px * c - py * s, px * s + py * c], wide: font.wide(sign.code) }
                            })
                            .collect();
                        stand_in |= made.stand_in;
                        // Letters drawn in layers, an outline and then the inside, get the same layers.
                        let layers = self.layers(host(j, *ink));
                        for (k, show) in layers.iter().enumerate() {
                            let ink = self.layout.trace.shows[*show].ink.rgb;
                            changes.sets.push(Set {
                                show: *show, pen: made.pen.clone(), puts: puts.clone(), rgb: (layers.len() == 1 && ink != look.rgb).then_some(look.rgb), thick,
                                says: made.says.clone().filter(|s| k == 0 && !s.is_empty()),
                            });
                        }
                        if made.stops.len() > 1 {
                            let text: String = token.text.chars().skip(at - token.from).collect();
                            let places = text.places();
                            for (k, stop) in made.stops[..made.stops.len() - 1].iter().enumerate() {
                                carets.push((at + places.get(k).copied().unwrap_or(0), x + laid.x + stop * look.size, y, look.size));
                            }
                            at += places.get(made.stops.len() - 1).copied().unwrap_or_else(|| text.chars().count());
                        }
                    }
                }
            }
            // The space behind it, for who reads or copies the text.
            let ends = matches!(token.parts.last(), Some(Part::Old(l, w, i)) if spaces.contains_key(&(*l, *w)) && *i + 1 == lines[*l].words[*w].letters.len());
            if !spaces.is_empty() && !ends && !back && self.tokens.get(j + 1).is_some_and(|t| !t.close) {
                let glyph = &self.layout.trace.glyphs[host(j, token.parts.iter().rev().find_map(|p| if let Part::New { ink, .. } = p { Some(*ink) } else { None }).unwrap_or(0))];
                let font = &self.layout.trace.fonts[glyph.font].font;
                if let Some(code) = font.code_of(' ').filter(|c| font.wide(*c) > 0.0) {
                    let (k, (px, py)) = (glyph.m, block.place(x + set.wide, y));
                    let put = Put { code, m: [k[0], k[1], k[2], k[3], px, py], wide: font.wide(code) };
                    changes.sets.push(Set { show: glyph.show, pen: Pen::Page(glyph.font), puts: vec![put], rgb: None, thick: None, says: None });
                }
            }
            let end = if back { x } else { x + set.wide };
            carets.push((token.from + token.text.chars().count(), end, y, carets.last().map_or(size, |c| c.3)));
        };
        // Where each letter of the page is in the text.
        let mut said: HashMap<(usize, usize, usize), usize> = HashMap::new();
        for t in &self.tokens {
            let mut at = t.from;
            for p in &t.parts {
                match p {
                    Part::Old(l, w, i) => {
                        said.insert((*l, *w, *i), at);
                        at += self.letter((*l, *w, *i)).text.chars().count();
                    }
                    Part::New { text, .. } => at += text.chars().count(),
                }
            }
        }
        // Lines above stay where they are.
        for l in (0..first).chain(end..n) {
            let line = &lines[l];
            let y = if l < first { line.y } else { line.y - grow };
            for (w, word) in line.words.iter().enumerate() {
                placed.insert((l, w), (word.x0(), word.x1(), y));
                let back = right_to_left_word(word);
                for (i, letter) in word.letters.iter().enumerate() {
                    stay.insert((l, w, i));
                    if let Some(at) = said.get(&(l, w, i)) {
                        let places = letter.text.places();
                        for (k, before) in places.iter().enumerate() {
                            #[allow(clippy::cast_precision_loss)]
                            let share = (letter.x1 - letter.x0) * k as f64 / places.len() as f64;
                            carets.push((at + before, if back { letter.x1 - share } else { letter.x0 + share }, y, letter.size));
                        }
                        if i + 1 == word.letters.len() && !word.cut {
                            carets.push((at + letter.text.chars().count(), if back { letter.x0 } else { letter.x1 }, y, letter.size));
                        }
                    }
                    let dy = y - line.y;
                    if dy.abs() > 1e-4 {
                        changes.moved.extend(letter.glyphs.iter().map(|g| (*g, (-dy * s, dy * c))));
                    }
                }
            }
            frame = joined(frame, [line.x0, y - 0.25 * line.size, line.x1, y + 0.8 * line.size]);
        }
        for row in &rows {
            for (j, x) in &row.words {
                put_word(*j, *x, row.y, &mut changes, &mut stay, &mut carets);
                let size = self.tall(*j);
                frame = joined(frame, [*x, row.y - 0.25 * size, x + self.done[*j].wide, row.y + 0.8 * size]);
            }
        }
        // Each new item gets its bullet or number.
        let mut items: Vec<f64> = rows.iter().filter(|r| r.item).map(|r| r.y).collect();
        let mut y = match (rows.last(), sync) {
            (Some(row), None) => row.y,
            _ => lines[n - 1].y - grow,
        };
        for item in &self.tail {
            y -= if *item { self.step() } else { block.lead };
            if *item {
                items.push(y);
            }
            frame = joined(frame, [lines[0].x0, y - 0.25 * size, lines[0].x0 + 1.0, y + 0.8 * size]);
        }
        for (k, y) in items.into_iter().enumerate() {
            let by = ((lines[0].y - y) * s, (y - lines[0].y) * c);
            if let Some(made) = self.numbers.get(k) {
                self.signs(made, block.marker[0], by, &mut changes);
                continue;
            }
            for g in block.marker.iter().map(|g| &self.layout.trace.glyphs[*g]) {
                let m = g.m;
                let put = Put { code: g.code, m: [m[0], m[1], m[2], m[3], m[4] + by.0, m[5] + by.1], wide: self.layout.trace.fonts[g.font].font.wide(g.code) };
                changes.sets.push(Set { show: g.show, pen: Pen::Page(g.font), puts: vec![put], rgb: None, thick: None, says: None });
            }
        }
        for (l, line) in lines.iter().enumerate() {
            for (w, word) in line.words.iter().enumerate() {
                for (i, letter) in word.letters.iter().enumerate() {
                    if !stay.contains(&(l, w, i)) {
                        letter.glyphs.iter().for_each(|g| {
                            changes.moved.remove(g);
                            changes.gone.insert(*g);
                        });
                    }
                }
            }
        }
        // Spaces go with the word before them.
        let mut last: HashSet<(usize, usize, usize)> = self.tokens.iter().filter_map(|t| if let Some(Part::Old(l, w, i)) = t.parts.last() { Some((*l, *w, *i)) } else { None }).collect();
        last.extend((0..first).chain(end..n).flat_map(|l| lines[l].words.iter().enumerate().map(move |(w, word)| (l, w, word.letters.len() - 1))));
        for ((l, w), glyphs) in &spaces {
            let i = lines[*l].words[*w].letters.len() - 1;
            let by = changes.moved.get(&lines[*l].words[*w].letters[i].glyphs[0]).copied();
            let stays = stay.contains(&(*l, *w, i)) && last.contains(&(*l, *w, i));
            for g in glyphs {
                if !stays {
                    changes.gone.insert(*g);
                } else if let Some(by) = by {
                    changes.moved.insert(*g, by);
                }
            }
        }
        if self.tokens.is_empty() {
            frame = block.frame();
        }
        let shapes = self.marks(&rows, first, sync, grow, &placed, &mut changes);
        self.drawn_letters(&rows, &placed, &mut changes);
        if !(changes.gone.is_empty() && changes.moved.is_empty() && changes.sets.is_empty()) {
            crate::marks::settle_list(doc, self.layout.trace.page.id);
        }
        let own = self.noted(doc, &rows, first, sync, grow, &placed);
        let lowest = frame[1];
        let was = block.frame()[1];
        let ids: HashSet<Id> = own.iter().map(|n| n.id).collect();
        let hole = if lowest < was - 0.01 { self.room(doc, lowest, was, (&shapes, &ids), &mut changes)? } else { None };
        for (b, made) in &self.below {
            let marker = &self.layout.blocks[*b].marker;
            let by = changes.moved.get(&marker[0]).copied().unwrap_or_default();
            for g in marker {
                changes.moved.remove(g);
                changes.gone.insert(*g);
            }
            self.signs(made, marker[0], by, &mut changes);
        }
        self.clear(&rows, &changes)?;
        remark(doc, self.layout.trace.page.id, own, hole.as_ref());
        write(doc, &self.layout.trace, &changes).map_err(Refused::Failed)?;
        sound(doc, &self.layout.trace, &changes)?;
        done.area = page_box(block.turn, frame);
        done.touched = joined(joined(done.area, block.area()), changes.reach(&self.layout.trace));
        done.stand_in = stand_in;
        carets.sort_by_key(|c| c.0);
        // Where one word ends and the next begins, both places are the same letter only at a cut.
        carets.dedup_by(|b, a| a.0 == b.0);
        let (space, step) = (self.space(n - 1), self.step());
        let placed_at = carets.clone();
        for (from, blank) in &self.blanks {
            let known = placed_at.binary_search_by_key(from, |c| c.0).ok().map(|i| placed_at[i]);
            let start = placed_at.first().map_or((0, block.left, lines[0].y, size), |c| *c);
            let (_, mut x, mut y, tall) = known.unwrap_or(start);
            if known.is_none() && !placed_at.is_empty() {
                y += u32::try_from(blank.matches(line_end).count()).map_or(0.0, f64::from) * block.lead;
            }
            if known.is_none() {
                carets.push((*from, x, y, tall));
            }
            for (k, c) in blank.chars().enumerate() {
                if line_end(c) {
                    let item = c == '\n' && lists(block);
                    let left = if item { lines[0].x0 } else if matches!(block.align, Align::Left | Align::Both) { block.left } else { x };
                    (x, y) = (left, y - if item { step } else { block.lead });
                } else {
                    x += if block.back { -space } else { space };
                }
                carets.push((from + k + 1, x, y, tall));
            }
        }
        if carets.is_empty() {
            carets.push((0, block.left, lines[0].y, size));
        }
        // The place where a word begins is that word's own.
        let words: HashSet<usize> = self.tokens.iter().map(|t| t.from).collect();
        let mut spread: Vec<_> = carets;
        spread.sort_by_key(|c| c.0);
        let mut carets: Vec<(usize, f64, f64, f64)> = Vec::new();
        for c in spread {
            match carets.last_mut() {
                Some(last) if last.0 == c.0 => {
                    if !words.contains(&c.0) {
                        *last = c;
                    }
                }
                _ => carets.push(c),
            }
        }
        done.carets = carets
            .into_iter()
            .map(|(at, x, y, size)| {
                let (a, b) = (block.place(x, y - 0.22 * size), block.place(x, y + 0.78 * size));
                (at, [a.0, a.1, b.0, b.1])
            })
            .collect();
        Ok(done)
    }

    /// The spaces that the file has behind each word: they draw nothing, but say where words end.
    fn spaces(&self) -> HashMap<(usize, usize), Vec<usize>> {
        let t = &self.layout.trace;
        let block = self.block;
        let mut out: HashMap<(usize, usize), Vec<usize>> = HashMap::new();
        for i in blanks(t) {
            let g = &t.glyphs[i];
            let (x, y) = crate::edit::layout::turned(block.turn, g.m[4], g.m[5]);
            let Some(l) = block.lines.iter().position(|l| (l.y - y).abs() < 0.2 * l.size && x > l.x0 && x < l.x1 + l.size) else { continue };
            let words = &block.lines[l].words;
            let before = (0..words.len()).filter(|w| words[*w].x1() < x + 0.15 * block.lines[l].size).max_by(|a, b| words[*a].x1().total_cmp(&words[*b].x1()));
            if let Some(w) = before {
                out.entry((l, w)).or_default().push(i);
            }
        }
        out
    }

    /// Where the page's words are now: the row they stand in, from, to and the baseline.
    fn now(&self, rows: &[Row], placed: &HashMap<(usize, usize), (f64, f64, f64)>) -> HashMap<(usize, usize), (usize, f64, f64, f64)> {
        let mut now: HashMap<(usize, usize), (usize, f64, f64, f64)> = placed.iter().map(|(k, v)| (*k, (1000 + k.0, v.0, v.1, v.2))).collect();
        for (r, row) in rows.iter().enumerate() {
            for (j, x) in &row.words {
                for p in &self.tokens[*j].parts {
                    if let Part::Old(l, w, _) = p {
                        now.entry((*l, *w)).or_insert((r, *x, x + self.done[*j].wide, row.y));
                    }
                }
            }
        }
        now
    }

    /// Where a set of words stands now, a run for each row, with the words that were put between two of them or in the
    /// place of some.
    fn spread(&self, rows: &[Row], words: &HashSet<(usize, usize)>, now: &HashMap<(usize, usize), (usize, f64, f64, f64)>) -> Vec<(f64, f64, f64)> {
        let mut out = runs(words, now);
        for (r, row) in rows.iter().enumerate() {
            for (j, x) in &row.words {
                let before = (0..*j).rev().find_map(|i| self.known(i));
                let after = (*j..self.tokens.len()).find_map(|i| self.known(i));
                // Or it is a part of one that was taken apart.
                let own = self.known(*j);
                let between = own.map_or_else(|| before.is_some_and(|w| words.contains(&w)) && after.is_some_and(|w| words.contains(&w)), |w| words.contains(&w));
                let instead = own.is_none() && words.iter().any(|w| before.is_none_or(|b| *w > b) && after.is_none_or(|a| *w < a));
                if between || instead {
                    let end = x + self.done[*j].wide;
                    let run = out.entry(r).or_insert((*x, end, row.y));
                    *run = (run.0.min(*x), run.1.max(end), row.y);
                }
            }
        }
        out.into_values().collect()
    }

    /// Links and the marks a person made on words of the block go with those words.
    fn noted(&self, doc: &Doc, rows: &[Row], first: usize, sync: Option<usize>, grow: f64, placed: &HashMap<(usize, usize), (f64, f64, f64)>) -> Vec<Noted> {
        let block = self.block;
        let mut out = Vec::new();
        let now = self.now(rows, placed);
        let turn = (block.turn.0, -block.turn.1);
        for (id, d) in annotations(doc, &self.layout.trace) {
            let kind = d.get("Subtype").and_then(Obj::name).unwrap_or_default().to_vec();
            if !["Link", "Highlight", "Underline", "StrikeOut", "Squiggly"].iter().any(|k| k.as_bytes() == kind) {
                continue;
            }
            let Ok(rect) = Area::try_from(doc.numbers_at(&d, "Rect")) else { continue };
            let quads = doc.numbers_at(&d, "QuadPoints");
            let boxes: Vec<Area> = if quads.len() >= 8 {
                let around = |q: &[f64]| q.chunks_exact(2).map(|p| [p[0], p[1], p[0], p[1]]).reduce(joined).unwrap_or(rect);
                quads.chunks_exact(8).map(around).collect()
            } else {
                vec![ordered(rect)]
            };
            let (mut done, mut rest, mut held): (Vec<Area>, Vec<Area>, bool) = (Vec::new(), Vec::new(), false);
            for area in boxes {
                let a = page_box(turn, area);
                let hit = block.lines.iter().enumerate().find(|(_, l)| {
                    let middle = l.y + 0.3 * l.size;
                    a[1] < middle && a[3] > middle && a[3] - a[1] < 2.4 * l.size && a[0] < l.x1 && a[2] > l.x0
                });
                let Some((li, line)) = hit.filter(|(l, _)| *l >= first && (sync.is_none_or(|s| *l < s) || grow != 0.0)) else {
                    rest.push(area);
                    continue;
                };
                let covered: HashSet<(usize, usize)> = (0..line.words.len())
                    .filter(|&w| {
                        let (x0, x1) = (line.words[w].x0(), line.words[w].x1());
                        a[2].min(x1) - a[0].max(x0) > 0.4 * (x1 - x0)
                    })
                    .map(|w| (li, w))
                    .collect();
                // On a part of a word.
                let on = |l: &&crate::edit::layout::Letter| a[2].min(l.x1) - a[0].max(l.x0) > 0.4 * (l.x1 - l.x0);
                let part = line.words.iter().enumerate().find_map(|(w, word)| Some((w, word.letters.iter().position(|l| on(&l))?, word.letters.iter().rposition(|l| on(&l))?)));
                if covered.is_empty() && part.is_none() {
                    rest.push(area);
                    continue;
                }
                held = true;
                if let Some((w, from, to)) = part.filter(|p| covered.is_empty() || (covered.len() == 1 && p.2 - p.1 + 1 < line.words[p.0].letters.len())) {
                    let (before, over) = (line.words[w].letters[from].x0 - a[0], a[2] - line.words[w].letters[to].x1);
                    let now = self.bit(rows, (li, w), from..=to, placed).map(|(x0, x1, y)| [x0 - before, y + a[1] - line.y, x1 + over, y + a[3] - line.y]);
                    if now.is_some() || covered.is_empty() {
                        done.extend(now);
                        continue;
                    }
                }
                let start = covered.iter().map(|&(l, w)| block.lines[l].words[w].x0()).fold(f64::MAX, f64::min);
                let end = covered.iter().map(|&(l, w)| block.lines[l].words[w].x1()).fold(f64::MIN, f64::max);
                let most = 0.35 * line.size;
                // It can begin inside of a word: behind the number that is written with it.
                let inside = covered.iter().map(|&(l, w)| &block.lines[l].words[w]).find(|w| (w.x0() - start).abs() < 0.01).map_or(most, |w| (0.6 * (w.x1() - w.x0())).max(most));
                // Over the bullet or number too.
                let marked = li == 0 && !block.marker.is_empty() && block.marker.iter().all(|g| page_box(turn, at_glyph(&self.layout.trace.glyphs[*g]))[0] > a[0] - most);
                let before = if marked { start - a[0] } else { (start - a[0]).clamp(-inside, most) };
                let over = (a[2] - end).clamp(-most, most);
                for (x0, x1, y) in self.spread(rows, &covered, &now) {
                    let new = [x0 - before, y + a[1] - line.y, x1 + over, y + a[3] - line.y];
                    // Two lines of one mark that meet in a row are one again.
                    match done.iter_mut().find(|d| (d[1] - new[1]).abs() < 1.0 && d[0] < new[2] + 0.6 * line.size && d[2] > new[0] - 0.6 * line.size) {
                        Some(d) => *d = joined(*d, new),
                        None => done.push(new),
                    }
                }
            }
            if held {
                let done = done.into_iter().map(|a| page_box(block.turn, a)).collect();
                out.push(Noted { id, kind, many: !quads.is_empty(), done, rest });
            }
        }
        out
    }

    /// Refuses lines that would run over other text.
    fn clear(&self, rows: &[Row], changes: &Changes) -> Result<(), Refused> {
        let over = |a: &Area, b: &Area| a[2].min(b[2]) - a[0].max(b[0]) > 1.0 && a[3].min(b[3]) - a[1].max(b[1]) > 0.8;
        let core = |turn: (f64, f64), x0: f64, x1: f64, y: f64, size: f64| page_box(turn, [x0, y - 0.05 * size, x1, y + 0.45 * size]);
        let block = self.block;
        let was: Vec<Area> = block.lines.iter().map(|l| core(block.turn, l.x0, l.x1, l.y, l.size)).collect();
        let size = block.lines[0].size;
        let new: Vec<Area> = rows
            .iter()
            .filter_map(|r| {
                let from = r.words.iter().map(|w| w.1).fold(f64::MAX, f64::min);
                let to = r.words.iter().map(|w| w.1 + self.done[w.0].wide).fold(f64::MIN, f64::max);
                (from < to).then(|| core(block.turn, from, to, r.y, size))
            })
            .collect();
        for other in self.layout.blocks.iter().filter(|b| !std::ptr::eq(*b, block)) {
            for line in &other.lines {
                for word in &line.words {
                    let area = core(other.turn, word.x0(), word.x1(), line.y, line.size);
                    if changes.moved.contains_key(&word.letters[0].glyphs[0]) || !new.iter().any(|n| over(n, &area)) || was.iter().any(|w| over(w, &area)) {
                        continue;
                    }
                    return Err(Refused::Room);
                }
            }
        }
        Ok(())
    }

    /// A program that lacked a letter's font drew the letter as a small picture: it goes with the word it stands at.
    fn drawn_letters(&self, rows: &[Row], placed: &HashMap<(usize, usize), (f64, f64, f64)>, changes: &mut Changes) {
        let block = self.block;
        let back = (block.turn.0, -block.turn.1);
        let now = self.now(rows, placed);
        for (i, d) in self.layout.trace.drawn.iter().enumerate().filter(|(_, d)| d.picture) {
            let a = page_box(back, d.area);
            let Some((l, line)) = block.lines.iter().enumerate().find(|(_, l)| in_line(&a, l.y, l.size) && a[0] > l.x0 - 1.5 * l.size && a[2] < l.x1 + 1.5 * l.size) else { continue };
            let away = |w: &Word| (w.x0() - a[2]).max(a[0] - w.x1()).max(0.0);
            let words = line.words.iter().enumerate().filter_map(|(w, word)| Some((word, now.get(&(l, w))?)));
            if let Some((word, (_, x0, _, y))) = words.min_by(|a, b| away(a.0).total_cmp(&away(b.0))) {
                let (dx, dy) = (x0 - word.x0(), y - line.y);
                if dx.abs() > 1e-4 || dy.abs() > 1e-4 {
                    let (c, s) = block.turn;
                    changes.pictures.push((i, Some([1.0, 0.0, 0.0, 1.0, dx * c - dy * s, dx * s + dy * c])));
                }
            }
        }
    }

    /// The runs of words with a line under them in the new rows: their tokens from left to right with where they start.
    fn lines_under(&self, rows: &[Row]) -> Vec<(f64, Vec<(usize, f64)>)> {
        let mut out: Vec<(f64, Vec<(usize, f64)>)> = Vec::new();
        for row in rows {
            let mut words = row.words.clone();
            words.sort_by(|a, b| a.1.total_cmp(&b.1));
            let runs = words.chunk_by(|a, b| self.tokens[a.0].under && self.tokens[b.0].under);
            out.extend(runs.filter(|r| self.tokens[r[0].0].under).map(|r| (row.y, r.to_vec())));
        }
        out
    }

    /// The word of the page that a token still has letters of.
    fn known(&self, token: usize) -> Option<(usize, usize)> {
        self.tokens[token].parts.iter().find_map(|p| if let Part::Old(l, w, _) = p { Some((*l, *w)) } else { None })
    }

    /// Where some letters of a word of the page stand now, as far as they are still there.
    fn bit(&self, rows: &[Row], word: (usize, usize), letters: std::ops::RangeInclusive<usize>, placed: &HashMap<(usize, usize), (f64, f64, f64)>) -> Option<(f64, f64, f64)> {
        let was = &self.block.lines[word.0].words[word.1];
        if let Some((x, _, y)) = placed.get(&word) {
            let by = x - was.x0();
            return Some((was.letters[*letters.start()].x0 + by, was.letters[*letters.end()].x1 + by, *y));
        }
        rows.iter().find_map(|row| {
            row.words.iter().find_map(|(j, x)| {
                let on = |p: &&Laid| matches!(p.part, LaidPart::Old(l, w, i) if (l, w) == word && letters.contains(&i));
                let end = |p: &Laid| if let LaidPart::Old(l, w, i) = p.part { let l = self.letter((l, w, i)); p.x + l.x1 - l.x0 } else { p.x };
                let parts = &self.done[*j].parts;
                Some((x + parts.iter().find(on)?.x, x + end(parts.iter().rfind(on)?), row.y))
            })
        })
    }

    /// Lines under words and boxes behind them follow their words. The shapes that are taken care of.
    fn marks(&self, rows: &[Row], first: usize, sync: Option<usize>, grow: f64, placed: &HashMap<(usize, usize), (f64, f64, f64)>, changes: &mut Changes) -> HashSet<usize> {
        let block = self.block;
        let marks = Marks::of(self.layout, block);
        let mut touched: HashMap<usize, Vec<(usize, Vec<Area>)>> = HashMap::new();
        let moves = |l: usize| l >= first && (sync.is_none_or(|s| l < s) || grow != 0.0);
        let now = self.now(rows, placed);
        let lined = self.lines_under(rows);
        for Mark { shape, part, words, thin, low, high, before, over, bit } in &marks.all {
            if !words.iter().any(|(l, _)| moves(*l)) {
                continue;
            }
            let whole: Vec<(f64, f64, f64)> = if let Some((from, to)) = *bit {
                words.iter().filter_map(|w| self.bit(rows, *w, from..=to, placed)).collect()
            } else if *thin {
                // On the lines that only went down it is as it was.
                let kept = words.iter().filter(|w| placed.contains_key(w)).copied().collect();
                let mut whole: Vec<(f64, f64, f64)> = runs(&kept, &now).into_values().collect();
                for (y, run) in &lined {
                    let mine = |i: usize| self.known(run[i].0).is_some_and(|w| words.contains(&w));
                    let other = |i: usize| self.known(run[i].0).is_some_and(|w| marks.under(w.0, w.1));
                    let (Some(mut a), Some(mut z)) = ((0..run.len()).find(|i| mine(*i)), (0..run.len()).rfind(|i| mine(*i))) else { continue };
                    // And what was typed beside it with the look of a marked one.
                    while a > 0 && !other(a - 1) {
                        a -= 1;
                    }
                    while z + 1 < run.len() && !other(z + 1) {
                        z += 1;
                    }
                    whole.push((run[a].1, run[z].1 + self.done[run[z].0].wide, *y));
                }
                whole
            } else {
                self.spread(rows, words, &now)
            };
            let areas = whole.iter().map(|(x0, x1, y)| page_box(block.turn, [x0 - before, y + low, x1 + over, y + high])).collect();
            touched.entry(*shape).or_default().push((*part, areas));
        }
        let mut out = HashSet::new();
        for (shape, parts) in touched {
            let gone: HashSet<usize> = parts.iter().map(|p| p.0).collect();
            let mut areas: Vec<Area> = self.layout.trace.shapes[shape].parts.iter().enumerate().filter(|(i, _)| !gone.contains(i)).map(|(_, a)| *a).collect();
            for area in parts.into_iter().flat_map(|p| p.1) {
                // Two parts of one colour that meet in a row are one.
                let meet = |a: &Area| (a[1] - area[1]).abs() < 0.6 && (a[3] - area[3]).abs() < 0.6 && area[3] - area[1] > 0.5 * block.lines[0].size && area[0] - a[2] < 0.6 * block.lines[0].size && a[0] - area[2] < 0.6 * block.lines[0].size;
                match areas.iter_mut().find(|a| meet(a)) {
                    Some(a) => *a = joined(*a, area),
                    None => areas.push(area),
                }
            }
            changes.bars.push(Bars { shape, areas });
            out.insert(shape);
        }
        // The colour behind one line must not go over words that moved up or down to it from another.
        let t = &self.layout.trace;
        let mut behind: Vec<usize> = (0..changes.bars.len()).filter(|i| t.shapes[changes.bars[*i].shape].fill.is_some() && changes.bars[*i].areas.iter().any(|a| (a[3] - a[1]).min(a[2] - a[0]) > 0.5 * block.lines[0].size)).collect();
        behind.sort_by_key(|i| t.shapes[changes.bars[*i].shape].range.start);
        for k in 1..behind.len() {
            let me = &t.shapes[changes.bars[behind[k]].shape];
            let fits = |s: &crate::edit::trace::Shape| {
                let within = |a: &Area| a[0] > s.clip[0] - 1.0 && a[1] > s.clip[1] - 1.0 && a[2] < s.clip[2] + 1.0 && a[3] < s.clip[3] + 1.0;
                s.scope == me.scope && s.fill == me.fill && s.stroke == me.stroke && changes.bars[behind[k]].areas.iter().all(within)
            };
            if let Some(host) = behind[..k].iter().copied().find(|h| fits(&t.shapes[changes.bars[*h].shape])) {
                let areas = std::mem::take(&mut changes.bars[behind[k]].areas);
                changes.bars[host].areas.extend(areas);
            }
        }
        // Words that were given a line of their own.
        let mut under: Vec<(usize, Area, u32)> = Vec::new();
        let show = self.layout.trace.glyphs[block.lines[0].words[0].letters[0].glyphs[0]].show;
        for (y, run) in &lined {
            if run.iter().any(|(j, _)| self.known(*j).is_some_and(|w| marks.under(w.0, w.1))) {
                continue;
            }
            let looks: Vec<Type> = run.iter().map(|(j, _)| self.first_look(*j)).collect();
            let size = looks.iter().map(|l| l.size).fold(0.0, f64::max);
            let mut at = 0;
            for same in looks.chunk_by(|a, b| a.rgb == b.rgb) {
                let last = at + same.len() - 1;
                // One line goes on over the space to the next colour.
                let end = if last + 1 < run.len() { run[last + 1].1 } else { run[last].1 + self.done[run[last].0].wide };
                under.push((show, page_box(block.turn, [run[at].1, y - 0.13 * size, end, y - 0.075 * size]), same[0].rgb));
                at = last + 1;
            }
        }
        changes.lines.extend(under);
        out
    }

    /// Makes room under the block: what is below in its column goes down, until a space swallows it.
    fn room(&self, doc: &mut Doc, lowest: f64, was: f64, held: (&HashSet<usize>, &HashSet<Id>), changes: &mut Changes) -> Result<Option<Hole>, Refused> {
        // The spaces of the page stay when there is room enough for all of it. Else the first ones are used up, and on
        // a full page each of them gives a part.
        for how in [Give::Little, Give::First, Give::Each] {
            match self.room_with(how, doc, lowest, was, held, changes) {
                Err(Refused::Room) => {}
                other => return other,
            }
        }
        Err(Refused::Room)
    }

    #[allow(clippy::too_many_lines)] // one list of what is below, looked at from the top
    fn room_with(&self, how: Give, doc: &mut Doc, lowest: f64, was: f64, (own, noted): (&HashSet<usize>, &HashSet<Id>), changes: &mut Changes) -> Result<Option<Hole>, Refused> {
        enum What<'a> {
            Text(&'a Block),
            Shape(usize),
            Picture(usize),
            Field(Area),
        }
        let block = self.block;
        let t = &self.layout.trace;
        let size = block.lines[0].size;
        let need = was - lowest;
        let back = (block.turn.0, -block.turn.1);
        let whole = page_box(back, t.page.area);
        let me = block.frame();
        let mut items: Vec<(Area, What)> = Vec::new();
        for b in self.layout.blocks.iter().filter(|b| !std::ptr::eq(*b, block)) {
            if (b.turn.0 - block.turn.0).abs() + (b.turn.1 - block.turn.1).abs() < 0.01 {
                items.push((b.frame(), What::Text(b)));
            } else {
                // Text that runs another way stays, and nothing may go over it.
                let a = page_box(back, b.area());
                if a[3] < was && a[0] < block.right && a[2] > block.left && a[3] > lowest - need {
                    return Err(Refused::Room);
                }
            }
        }
        let backdrop = |a: &Area| a[2] - a[0] > 0.9 * (whole[2] - whole[0]) && a[3] - a[1] > 0.7 * (whole[3] - whole[1]);
        for (i, s) in t.shapes.iter().enumerate().filter(|(i, _)| !own.contains(i)) {
            let a = page_box(back, s.area);
            if !backdrop(&a) && share(s.area, t.page.area) > 0.0 {
                items.push((a, What::Shape(i)));
            }
        }
        let moved: HashSet<usize> = changes.pictures.iter().map(|p| p.0).collect();
        for (i, d) in t.drawn.iter().enumerate().filter(|(i, d)| d.picture && !moved.contains(i)) {
            let a = page_box(back, d.area);
            if !backdrop(&a) {
                items.push((a, What::Picture(i)));
            }
        }
        for a in t.fields.iter().map(|a| page_box(back, *a)).filter(|a| !backdrop(a)) {
            items.push((a, What::Field(a)));
        }
        // The box it stands in ends where that says; under it goes what is past the box.
        let rules = Rules::of(t, block.turn);
        let cell = block.cell.filter(|c| c[3] - c[1] < 0.75 * (whole[3] - whole[1]));
        let mut span = (block.left.min(me[0]), block.right.max(me[2]));
        let mut line = was;
        let mut by = need;
        if let Some(c) = cell {
            // Inside the box there may be room, under the last thing in it.
            let below = items.iter().filter(|(a, w)| matches!(w, What::Text(_) | What::Picture(_)) && a[0] < span.1 && a[2] > span.0 && a[3] <= was + 0.1 * size && a[1] > c[1] - 0.5).map(|(a, _)| a[3]).fold(f64::MIN, f64::max);
            let under = items.iter().filter(|(a, w)| matches!(w, What::Text(_)) && a[0] < c[2] && a[2] > c[0] && a[1] > c[1] - 0.5 && a[3] < c[3] + 0.5).map(|(a, _)| a[1]).fold(was, f64::min);
            if below == f64::MIN {
                // As much space above the line as there was, but no more than the text's own.
                let pad = (under - c[1]).clamp(0.0, 0.35 * size);
                by = c[1] + pad - lowest;
                if by <= 0.05 {
                    return Ok(None);
                }
                line = c[1] + 0.6;
                // The whole row goes, as wide as the lines that end it.
                loop {
                    // The boxes that colour the other cells of the row, too.
                    let beside = |a: &Area| (a[1] - c[1]).abs() < 2.6 && (a[3] - c[3]).abs() < 2.6 && a[0] < span.1 + 5.0 && a[2] > span.0 - 5.0;
                    let boxed = items.iter().filter(|(a, w)| matches!(w, What::Shape(_)) && beside(a)).fold(span, |s, (a, _)| (s.0.min(a[0]), s.1.max(a[2])));
                    let wider = rules.flat.iter().filter(|r| (r.2 - c[1]).abs() < 2.6 && r.0 < boxed.1 + 5.0 && r.1 > boxed.0 - 5.0).fold(boxed, |s, r| (s.0.min(r.0), s.1.max(r.1)));
                    if wider == span {
                        break;
                    }
                    span = wider;
                }
            }
        }
        items.sort_by(|a, b| b.0[3].total_cmp(&a.0[3]));
        let gap = if how == Give::Little { 1.3 } else { 0.25 } * size;
        // Under the text of the page stands what every page has at its foot: that stays.
        let foot = {
            let lowest = whole[1] + 0.085 * (whole[3] - whole[1]);
            // Words on a picture that begins higher up go where the picture goes.
            let held = |a: &Area| items.iter().any(|(o, w)| !matches!(w, What::Text(_)) && o[3] > lowest && o[0] < a[0] + 1.0 && o[1] < a[1] + 1.0 && o[2] > a[2] - 1.0 && o[3] > a[3]);
            let feet = items.iter().filter(|(a, w)| matches!(w, What::Text(b) if b.lines.len() < 3) && a[3] < lowest && !held(a)).map(|(a, _)| a[3]).fold(f64::MIN, f64::max);
            if feet > f64::MIN && !items.iter().any(|(a, w)| matches!(w, What::Text(_)) && a[1] < feet + 0.8 * size && a[3] > feet + 0.1) && block.frame()[1] > feet { feet + 0.4 * size } else { whole[1] + 14.0 }
        };
        let top = if cell.is_some() && line < was - 0.01 { line } else { lowest + by };
        let (mut low, mut goes, mut spans, mut settled, mut cuts);
        let begin = span;
        let mut with: HashSet<usize> = HashSet::new();
        loop {
            span = begin;
            (low, goes, spans, settled, cuts) = (top, Vec::<usize>::new(), Vec::<usize>::new(), false, vec![(f64::MAX, by)]);
            let mut by = by;
            for (k, (a, what)) in items.iter().enumerate() {
                // The line at the side of a table is a part of it.
                let edge = if matches!(what, What::Shape(_)) { -2.0 } else { 0.5 };
                if !with.contains(&k) && (a[2] <= span.0 + edge || a[0] >= span.1 - edge) {
                    continue;
                }
                // Lines set close reach into each other.
                let above = if matches!(what, What::Text(_) | What::Field(_)) { a[3] > line + 0.5 * size } else { a[3] >= line - 0.01 };
                if above {
                    // It starts above: a box around grows, a picture beside stays.
                    if a[1] < line - 0.5 {
                        match what {
                            // One that only just reaches up here and is not around the block goes as a whole.
                            What::Shape(_) if a[3] < line + 1.2 * size && a[1] < line - 1.5 * size && (a[0] > me[0] + size || a[2] < me[2] - size) => {
                                goes.push(k);
                                low = low.min(a[1]);
                            }
                            What::Shape(_) => spans.push(k),
                            What::Picture(_) => {
                                if a[2].min(span.1) - a[0].max(span.0) > 2.0 && share(page_box(block.turn, me), t.drawn[if let What::Picture(i) = what { *i } else { 0 }].area) < 0.5 {
                                    return Err(Refused::Room);
                                }
                            }
                            What::Text(_) => {}
                            What::Field(_) => {
                                if a[2].min(me[2]) - a[0].max(me[0]) > 2.0 && a[3] < me[3] {
                                    return Err(Refused::Room);
                                }
                            }
                        }
                    }
                    continue;
                }
                if a[3] < foot && matches!(what, What::Text(_)) {
                    continue;
                }
                if low - a[3] >= by + gap {
                    settled = true;
                    break;
                }
                if how == Give::Each {
                    // A box around ends before the next thing begins.
                    low = spans.iter().map(|s| items[*s].0[1]).filter(|b| *b >= a[3] - 0.01).fold(low, f64::min);
                    let give = (low - a[3] - (0.4 * (low - a[3])).max(0.3 * size)).min(by);
                    if give > 0.0 {
                        by -= give;
                        cuts.push((a[3], by));
                    }
                    if by < 0.05 {
                        settled = true;
                        break;
                    }
                }
                goes.push(k);
                low = low.min(a[1]);
                span = (span.0.min(a[0]), span.1.max(a[2]));
            }
            // The words beside a field of a form say what goes there.
            let asks = |b: &Block, f: &Area| b.lines.len() < 3 && b.lines[0].y > f[1] - 0.2 * size && b.lines[0].y < f[3] && {
                let me = b.frame();
                (me[2] - f[0]).abs().min((me[0] - f[2]).abs()) < 15.0 * size
            };
            // What stands in a row with something short that goes down belongs to it.
            let row = |a: &Block, b: &Block| a.lines.len() < 3 && b.lines.len() < 3 && a.lines.iter().any(|m| b.lines.iter().any(|n| (m.y - n.y).abs() < 0.1 * m.size));
            let left = items.iter().enumerate().find_map(|(k, (a, what))| {
                let mate = |g: &usize| match (what, &items[*g].1) {
                    (What::Text(b), What::Text(o)) => row(o, b),
                    (What::Field(f), What::Text(o)) => asks(o, f),
                    (What::Text(b), What::Field(f)) => asks(b, f),
                    (What::Field(f), What::Field(o)) => (f[1] - o[1]).abs() < 2.0 && (f[3] - o[3]).abs() < 2.0,
                    // The line drawn around a field.
                    (What::Shape(_), What::Field(f)) => a.iter().zip(f).all(|(a, f)| (a - f).abs() < 4.0),
                    // A number that is drawn, before the words it counts.
                    (What::Picture(_), What::Text(o)) => o.lines.iter().any(|l| in_line(a, l.y, l.size) && a[2] > l.x0 - 5.0 * l.size && a[0] < l.x1 + 1.5 * l.size),
                    _ => false,
                };
                (a[3] < line - 0.01 && !with.contains(&k) && !goes.contains(&k) && goes.iter().any(mate)).then_some(k)
            });
            let Some(k) = left else { break };
            with.insert(k);
        }
        if !settled && low - cuts[cuts.len() - 1].1 < foot {
            return Err(Refused::Room);
        }
        // Boxes that hold what moves grow with it; one that ends in the space that is used up stays.
        let bottom = low;
        let gap = Gap { turn: block.turn, from: span.0 - 2.5, to: span.1 + 2.5, past: line, by };
        let hole = Hole { gap, bottom, cuts };
        let mut fields: Vec<(Area, (f64, f64))> = Vec::new();
        let spaces: Vec<usize> = blanks(t).collect();
        for k in goes {
            let by = hole.down(items[k].0[3]);
            let shift = hole.shift(by);
            match &items[k].1 {
                What::Text(b) => {
                    let glyphs = b.lines.iter().flat_map(|l| &l.words).flat_map(|w| &w.letters).flat_map(|l| &l.glyphs).chain(&b.marker);
                    changes.moved.extend(glyphs.map(|g| (*g, shift)));
                    changes.moved.extend(spaces.iter().filter(|g| spaced(t, b, **g)).map(|g| (*g, shift)));
                }
                What::Shape(i) => changes.stretched.push((*i, Gap { from: f64::MIN, to: f64::MAX, past: gap.past.max(items[k].0[3] + 1.0), by, ..gap })),
                What::Picture(i) => changes.pictures.push((*i, Some([1.0, 0.0, 0.0, 1.0, shift.0, shift.1]))),
                What::Field(a) => fields.push((*a, shift)),
            }
        }
        for k in spans {
            let (a, What::Shape(i)) = (&items[k].0, &items[k].1) else { continue };
            // Its end moves when what it ends moves.
            if a[1] >= bottom - by - 0.5 || a[1] >= bottom - 2.0 * size {
                // A box around all of it grows as one.
                let all = a[0] <= span.0 + 1.0 && a[2] >= span.1 - 1.0;
                let by = hole.down(a[1]);
                // One that is cut off right there can't be seen to grow.
                let clip = page_box(back, t.shapes[*i].clip);
                if by > 1.0 && a[1] - by < clip[1] - 1.0 && clip[1] > whole[1] + 1.0 && a[1] < was + 0.5 * size && a[0] < me[0] + 1.0 && a[2] > me[2] - 1.0 {
                    return Err(Refused::Room);
                }
                // Round corners go as they are.
                let past = if t.shapes[*i].round { f64::midpoint(a[1], a[3]) } else { gap.past };
                changes.stretched.push((*i, if all { Gap { from: f64::MIN, to: f64::MAX, past, by, ..gap } } else { Gap { past, by, ..gap } }));
            }
        }
        for (id, d) in annotations(doc, t).into_iter().filter(|(id, _)| !noted.contains(id)) {
            let Ok(r) = Area::try_from(doc.numbers_at(&d, "Rect")) else { continue };
            let me = page_box(back, ordered(r));
            let field = d.is("Subtype", "Widget").then(|| fields.iter().find(|f| f.0.iter().zip(&me).all(|(a, b)| (a - b).abs() < 0.01)).map(|f| f.1));
            let Some(shift) = field.unwrap_or_else(|| hole.takes(ordered(r))) else { continue };
            let quads = doc.numbers_at(&d, "QuadPoints");
            doc.change(id, |d| {
                d.set("Rect", numbers(&[r[0] + shift.0, r[1] + shift.1, r[2] + shift.0, r[3] + shift.1]));
                if !quads.is_empty() {
                    let moved: Vec<f64> = quads.iter().enumerate().map(|(i, v)| v + if i % 2 == 0 { shift.0 } else { shift.1 }).collect();
                    d.set("QuadPoints", numbers(&moved));
                }
            });
        }
        Ok(Some(hole))
    }
}

/// The letters of the page that draw nothing: the spaces between words.
fn blanks(t: &Trace) -> impl Iterator<Item = usize> {
    t.glyphs.iter().enumerate().filter(|(_, g)| t.fonts[g.font].font.says(g.code).map_or(g.code == 32, |s| !s.is_empty() && s.trim().is_empty())).map(|(i, _)| i)
}

/// Whether a space at `glyph` stands in a line of the block.
fn spaced(t: &Trace, block: &Block, glyph: usize) -> bool {
    let m = t.glyphs[glyph].m;
    let (x, y) = crate::edit::layout::turned(block.turn, m[4], m[5]);
    block.lines.iter().any(|l| (l.y - y).abs() < 0.2 * l.size && x > l.x0 && x < l.x1 + l.size)
}

/// Whether something is about as high as a letter of a line, and stands in it.
fn in_line(a: &Area, y: f64, size: f64) -> bool {
    let high = a[3] - a[1];
    high > 0.3 * size && high < 1.7 * size && a[2] - a[0] < 4.0 * size && a[1] < y + 0.3 * size && a[3] > y + 0.3 * size && a[1] > y - 0.6 * size
}

fn at_glyph(g: &Glyph) -> Area {
    [g.m[4], g.m[5], g.m[4], g.m[5]]
}

fn ordered(r: Area) -> Area {
    [r[0].min(r[2]), r[1].min(r[3]), r[0].max(r[2]), r[1].max(r[3])]
}

/// Room that was made in a page.
struct Hole {
    gap: Gap,
    /// Under this nothing moved.
    bottom: f64,
    /// How far things went down, by the height from which on they did.
    cuts: Vec<(f64, f64)>,
}

/// Which spaces give way to more lines.
#[derive(Clone, Copy, PartialEq, Eq)]
enum Give {
    /// Only one that stays a space after it.
    Little,
    /// The first that is large enough.
    First,
    /// Each one a part.
    Each,
}

impl Hole {
    /// How far what begins at this height went down.
    fn down(&self, y: f64) -> f64 {
        self.cuts.iter().rev().find(|c| y <= c.0 + 0.01).map_or(0.0, |c| c.1)
    }

    fn shift(&self, by: f64) -> (f64, f64) {
        (by * self.gap.turn.1, -by * self.gap.turn.0)
    }

    /// Where something here went, when it went down.
    fn takes(&self, area: Area) -> Option<(f64, f64)> {
        let g = &self.gap;
        let a = page_box((g.turn.0, -g.turn.1), area);
        (a[3] <= g.past + 1.0 && a[1] >= self.bottom - 2.0 && a[2] >= g.from && a[0] <= g.to).then(|| self.shift(self.down(a[3])))
    }
}

/// A link or mark on words of the block: its boxes there, where they are now, and those elsewhere.
struct Noted {
    id: Id,
    kind: Vec<u8>,
    many: bool,
    done: Vec<Area>,
    rest: Vec<Area>,
}

fn annotations(doc: &Doc, trace: &Trace) -> Vec<(Id, Dict)> {
    let object = doc.get(trace.page.id);
    let Some(dict) = object.dict() else { return Vec::new() };
    let all = doc.at(dict, "Annots");
    all.array().unwrap_or_default().iter().filter_map(Obj::id).filter_map(|id| Some((id, doc.get(id).dict()?.clone()))).collect()
}

/// Gives links and marks the boxes that their words have now.
fn remark(doc: &mut Doc, page: Id, noted: Vec<Noted>, hole: Option<&Hole>) {
    for n in noted {
        let mut areas = n.done;
        for a in n.rest {
            let by = hole.and_then(|h| h.takes(a)).unwrap_or_default();
            areas.push([a[0] + by.0, a[1] + by.1, a[2] + by.0, a[3] + by.1]);
        }
        let Some(all) = areas.iter().copied().reduce(joined) else {
            // None of its words is left.
            let popup = doc.get(n.id).dict().and_then(|d| d.get("Popup").and_then(Obj::id));
            crate::marks::change_list(doc, page, |list| list.retain(|v| v.id() != Some(n.id) && (popup.is_none() || v.id() != popup)));
            continue;
        };
        let corners: Vec<f64> = areas.iter().flat_map(|a| [a[0], a[3], a[2], a[3], a[0], a[1], a[2], a[1]]).collect();
        let mark = doc.get(n.id);
        let look = mark.dict().filter(|_| n.kind == b"Highlight").map(|d| {
            let rgb = <[f64; 3]>::try_from(doc.numbers_at(d, "C")).unwrap_or([1.0, 0.9, 0.3]);
            let opaque = doc.at(d, "CA").number().unwrap_or(1.0);
            crate::marks::highlight_look(doc, all, &corners, rgb, opaque)
        });
        let many = areas.len() > 1 || n.many;
        doc.change(n.id, |d| {
            d.set("Rect", numbers(&all));
            if many {
                d.set("QuadPoints", numbers(&corners));
            }
            match look {
                Some(look) => d.set("AP", Dict::new().with("N", look)),
                // Programs draw the others from their colour.
                None if n.kind != b"Link" => drop(d.remove("AP")),
                None => {}
            }
        });
    }
}

/// Reads the page again and holds it against what was meant: every letter in its place, and none hidden.
fn sound(doc: &Doc, was: &Trace, changes: &Changes) -> Result<(), Refused> {
    const NEAR: f64 = 0.2;
    let now = trace(doc, &was.page);
    let shown = |clip: &Area, m: &[f64; 6]| {
        let (x, y) = at(*m, 0.2, 0.2);
        x > clip[0] - 1.0 && x < clip[2] + 1.0 && y > clip[1] - 1.0 && y < clip[3] + 1.0
    };
    // What is painted over a place after the operator that shows a letter there.
    let covered = |t: &Trace, g: &crate::edit::trace::Glyph| {
        let (x, y) = at(g.m, 0.2, 0.2);
        let show = &t.shows[g.show];
        t.shapes.iter().any(|s| {
            s.fill.is_some() && !s.curved && s.scope == show.scope && s.range.start > show.range.start
                && s.parts.iter().any(|p| x > p[0] && x < p[2] && y > p[1] && y < p[3])
        })
    };
    let space = |f: &crate::fonts::Font, code: u32| f.says(code).map_or(code == 32, |s| !s.is_empty() && s.trim().is_empty());
    let blank = |t: &Trace, g: &crate::edit::trace::Glyph| space(&t.fonts[g.font].font, g.code);
    // code, place, whether it can be seen.
    let mut meant: Vec<(u32, f64, f64, bool)> = Vec::new();
    for (i, g) in was.glyphs.iter().enumerate().filter(|(i, g)| !changes.gone.contains(i) && !blank(was, g)) {
        let by = changes.moved.get(&i).copied().unwrap_or_default();
        meant.push((g.code, g.m[4] + by.0, g.m[5] + by.1, shown(&was.shows[g.show].clip, &g.m) && !covered(was, g)));
    }
    for set in &changes.sets {
        let font = match &set.pen {
            Pen::Page(f) => &was.fonts[*f].font,
            Pen::Object(_, f) => f,
        };
        meant.extend(set.puts.iter().filter(|p| !space(font, p.code)).map(|p| (p.code, p.m[4], p.m[5], true)));
    }
    let count = now.glyphs.iter().filter(|g| !blank(&now, g)).count();
    if meant.len() != count {
        return Err(Refused::Failed(format!("{count} letters for {}", meant.len())));
    }
    #[allow(clippy::cast_possible_truncation)]
    let key = |code: u32, x: f64, y: f64| (code, (x / 2.0).floor() as i64, (y / 2.0).floor() as i64);
    let mut there: HashMap<_, Vec<(f64, f64, bool)>> = HashMap::new();
    let moved = !changes.moved.is_empty() || !changes.sets.is_empty();
    let hidden: Vec<bool> = now.glyphs.iter().map(|g| moved && covered(&now, g)).collect();
    for (g, hidden) in now.glyphs.iter().zip(hidden) {
        there.entry(key(g.code, g.m[4], g.m[5])).or_default().push((g.m[4], g.m[5], shown(&now.shows[g.show].clip, &g.m) && !hidden));
    }
    for (code, x, y, seen) in meant {
        let (_, i, j) = key(code, x, y);
        let mut near = (-1..=1).flat_map(|a| (-1..=1).map(move |b| (code, i + a, j + b)));
        let found = near.find_map(|k| {
            let all = there.get_mut(&k)?;
            let at = all.iter().position(|o| (o.0 - x).abs() < NEAR && (o.1 - y).abs() < NEAR && (o.2 || !seen))?;
            Some(all.swap_remove(at))
        });
        if found.is_none() {
            return Err(Refused::Failed(format!("letter {code} is not at {x:.1} {y:.1}")));
        }
    }
    Ok(())
}

/// The run that some words make in each row; what stands between two of them is in it.
fn runs(words: &HashSet<(usize, usize)>, now: &HashMap<(usize, usize), (usize, f64, f64, f64)>) -> HashMap<usize, (f64, f64, f64)> {
    let mut out: HashMap<usize, (f64, f64, f64)> = HashMap::new();
    for (r, x0, x1, y) in words.iter().filter_map(|w| now.get(w)) {
        let run = out.entry(*r).or_insert((*x0, *x1, *y));
        *run = (run.0.min(*x0), run.1.max(*x1), *y);
    }
    out
}

fn right_to_left_word(word: &Word) -> bool {
    word.letters.iter().any(|l| l.text.chars().any(right_to_left))
}

/// The syllables of a text by the place of their first letter.
trait Places {
    fn places(&self) -> Vec<usize>;
    fn graphemes_len(&self) -> usize;
}

impl Places for str {
    fn places(&self) -> Vec<usize> {
        use unicode_segmentation::UnicodeSegmentation;
        self.graphemes(true).scan(0, |at, g| {
            let here = *at;
            *at += g.chars().count();
            Some(here)
        }).collect()
    }

    fn graphemes_len(&self) -> usize {
        use unicode_segmentation::UnicodeSegmentation;
        self.graphemes(true).count().max(1)
    }
}
