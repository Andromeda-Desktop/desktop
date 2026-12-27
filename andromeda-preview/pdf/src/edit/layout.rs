//! What a page's letters make up: words, lines, paragraphs, items of lists and the cells of tables, with their places.
//! A PDF holds none of it. It is read from where the letters stand, the rules between them, and the document's own
//! structure when it has one.

use crate::akruti;
use crate::doc::{Doc, Page};
use crate::edit::trace::{Area, Trace, at, joined, trace};
use crate::legacy::{self, Keys};
use crate::object::{Dict, Id, Obj};
use std::collections::{HashMap, HashSet};
use std::rc::Rc;
use unicode_segmentation::UnicodeSegmentation;

/// The least a caret can stand beside: a letter, a syllable, or two letters drawn as one.
#[derive(Clone, Debug)]
pub struct Letter {
    pub text: String,
    /// Which of [`Trace::glyphs`] draw it, the first in its place.
    pub glyphs: Vec<usize>,
    /// Along the line.
    pub x0: f64,
    pub x1: f64,
    /// Its own baseline.
    pub y: f64,
    pub size: f64,
}

#[derive(Clone, Debug, Default)]
pub struct Word {
    pub letters: Vec<Letter>,
    /// It stands against the word before it, as signs of Chinese and Japanese do.
    pub close: bool,
    /// It ends in a hyphen that is there because the line ends.
    pub cut: bool,
}

impl Word {
    #[must_use]
    pub fn text(&self) -> String {
        self.letters.iter().map(|l| l.text.as_str()).collect()
    }

    #[must_use]
    pub fn x0(&self) -> f64 {
        self.letters.iter().map(|l| l.x0).fold(f64::MAX, f64::min)
    }

    #[must_use]
    pub fn x1(&self) -> f64 {
        self.letters.iter().map(|l| l.x1).fold(f64::MIN, f64::max)
    }
}

#[derive(Clone, Debug)]
pub struct Line {
    /// In the order they are read.
    pub words: Vec<Word>,
    pub x0: f64,
    pub x1: f64,
    pub y: f64,
    pub size: f64,
}

impl Line {
    #[must_use]
    pub fn text(&self) -> String {
        let mut out = String::new();
        for (i, w) in self.words.iter().enumerate() {
            if i > 0 && !w.close {
                out.push(' ');
            }
            out.push_str(&w.text());
        }
        out
    }

    pub(crate) fn letters(&self) -> impl Iterator<Item = &Letter> {
        self.words.iter().flat_map(|w| &w.letters)
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Kind {
    /// One line that stands alone: a title, a label, a number.
    Line,
    Paragraph,
    Item,
    Cell,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Align {
    Left,
    Center,
    Right,
    Both,
}

/// Lines that are written as one.
#[derive(Clone, Debug)]
pub struct Block {
    pub kind: Kind,
    /// The direction its lines run in, as cosine and sine; places in it are along and across that.
    pub turn: (f64, f64),
    pub lines: Vec<Line>,
    /// The letters of its bullet or number.
    pub marker: Vec<usize>,
    /// What the bullet or number says.
    pub sign: String,
    pub align: Align,
    /// Between these its lines are set; the first one starts at its own place.
    pub left: f64,
    pub right: f64,
    /// From one baseline to the next.
    pub lead: f64,
    /// It reads from right to left.
    pub back: bool,
    /// The box it stands in, when lines are drawn around it.
    pub cell: Option<Area>,
    /// Set to have every line made again, after another alignment.
    pub again: bool,
}

/// A sentence that runs from one line into the next.
fn goes_on(line: &Line, next: &Line) -> bool {
    let small = |w: &Word| w.text().chars().next().is_some_and(char::is_lowercase);
    small(&next.words[0]) && !line.words.last().is_some_and(|w| w.text().ends_with(['.', ':', '!', '?', ';', ',']))
}

fn site(l: &Line) -> bool {
    let first = l.words[0].text();
    l.words.len() < 4 && (first.starts_with("www.") || first.contains("://") || l.words.last().is_some_and(|w| w.text().contains('@')))
}

/// "44600 Kathmandu", alone in a line.
fn place(l: &Line) -> bool {
    let first = l.words[0].text();
    (4..=6).contains(&first.len()) && first.chars().all(|c| c.is_ascii_digit()) && (2..5).contains(&l.words.len()) && l.words[1].text().chars().next().is_some_and(char::is_uppercase)
}

/// "Marineville NY 12123" and then one word more: the lines of an address.
fn coded(line: &Line, next: &Line) -> bool {
    let code = line.words.last().map(Word::text).unwrap_or_default();
    let code = code.trim_end_matches(',');
    let long = (4..=6).contains(&code.len()) && code.chars().all(|c| c.is_ascii_digit());
    long && (2..6).contains(&line.words.len()) && next.words.len() < 3 && [line, next].iter().all(|l| l.words[0].text().chars().next().is_some_and(char::is_uppercase))
}

/// "Phone: …", "x = …": a name and what it stands for.
fn named(l: &Line) -> bool {
    let first = l.words[0].text();
    (first.ends_with(':') && first.chars().next().is_some_and(|c| !c.is_lowercase())) || l.words.get(1).is_some_and(|w| matches!(w.text().as_str(), "=" | ":" | "\u{2190}"))
}

#[derive(Clone, Copy, PartialEq, Eq, PartialOrd, Ord)]
enum Stack {
    No,
    /// When there was room for the next word, somebody ended the line.
    Likely,
    /// Whatever room there was.
    Sure,
}

/// Lines that each begin anew, like the parts of an address or a few short remarks.
fn stacked(lines: &[Line]) -> Stack {
    if lines.len() < 2 {
        return Stack::No;
    }
    let begins = |l: &Line| {
        let text = l.words[0].text();
        site(l) || text.chars().next().is_some_and(|c| c.is_uppercase() || c.is_ascii_digit() || matches!(c, '(' | '[' | '{' | '"' | '\u{201c}'))
    };
    if !lines[1..].iter().all(begins) {
        return Stack::No;
    }
    // What a word is for the look of a line.
    let sort = |w: &Word| {
        let text = w.text();
        let mut all = text.chars().filter(|c| c.is_alphanumeric());
        match all.next() {
            Some(c) if c.is_numeric() => 'n',
            Some(c) if c.is_uppercase() && all.clone().next().is_some() && all.all(|c| !c.is_lowercase()) => 'A',
            Some(c) if c.is_uppercase() => 'U',
            Some(_) => 'l',
            None => '-',
        }
    };
    let sorts: Vec<String> = lines.iter().map(|l| l.words.iter().map(sort).collect()).collect();
    if lines[1..].iter().all(named) || lines[1..].iter().all(site) {
        return Stack::Likely;
    }
    // "Oct. 24 …" under "Oct. 31 …", "2020 estimate" under "2021 estimate".
    let same = sorts.iter().all(|s| *s == sorts[0]) && sorts[0].len() > 1 && sorts[0].contains('n');
    if same || sorts.iter().all(|s| s.starts_with("Un-") || s.starts_with("n-")) {
        return Stack::Sure;
    }
    // In a title every word begins large, so there it tells nothing.
    let count = |c: char| sorts.iter().map(|s| s.matches(c).count()).sum::<usize>();
    let (large, all) = (count('U') + count('A'), count('U') + count('A') + count('l'));
    if large * 10 <= all * 6 && count('l') > 0 {
        return Stack::Likely;
    }
    // A line that ends early by the others' width is one that somebody ended.
    let widest = lines.iter().map(|l| l.x1 - l.x0).fold(0.0, f64::max);
    let early = lines.len() > 2 && count('A') * 2 < all && lines.windows(2).any(|p| widest - (p[0].x1 - p[0].x0) > p[1].words[0].x1() - p[1].words[0].x0() + 0.9 * p[0].size);
    if early { Stack::Likely } else { Stack::No }
}

/// A line that ends although the next word had room on it: a person ended it, or a program that lists things.
pub(crate) fn ended(block: &Block, l: usize) -> bool {
    let (Some(line), Some(next)) = (block.lines.get(l), block.lines.get(l + 1)) else { return false };
    let first = &next.words[0];
    if first.close || line.words.last().is_some_and(|w| w.cut) {
        return false;
    }
    // The word after a sentence's end is often long; a line is short only by more than what sets lines apart.
    let wide = first.x1() - first.x0() + 0.3 * line.size;
    // Signs that must not begin or end a line take one or two of them along.
    let wide = if first.text().chars().next().is_some_and(ideograph) { wide + 1.7 * line.size } else { wide };
    let room = match block.align {
        Align::Center => (block.right - block.left) - (line.x1 - line.x0),
        _ if block.back => line.x0 - block.lines.iter().map(|l| l.x0).fold(f64::MAX, f64::min).max(block.left),
        Align::Right => line.x0 - block.left,
        _ => block.lines.iter().map(|l| l.x1).fold(f64::MIN, f64::max).min(block.right) - line.x1,
    };
    let far = if block.align == Align::Left && !block.back { block.right - line.x1 } else { room };
    // An address of mail or the web, "Phone: …": those have a line of their own.
    let certain = named(next) && next.text().chars().any(|c| c.is_ascii_digit()) && line.words.len() < 8 && far > line.size;
    if site(next) || place(next) || coded(line, next) || certain || (named(next) && far > wide + 0.6 * line.size) {
        return true;
    }
    match stacked(&block.lines) {
        Stack::Sure => return true,
        Stack::Likely if far > wide + 0.6 * line.size => return true,
        _ => {}
    }
    if !block.back && room > wide + 0.6 * line.size && matches!(block.align, Align::Right | Align::Center) && goes_on(line, next) {
        return false;
    }
    let widest = block.lines.iter().map(|l| l.x1 - l.x0).fold(0.0, f64::max);
    // Centred lines that all stay well inside of their room, like an address, end where a person ended them.
    if block.align == Align::Center && widest < 0.85 * (block.right - block.left) && room > wide + 0.6 * line.size {
        return true;
    }
    // Nor does text that is set to a width leave its longest line for the end.
    let last = block.lines.last().map_or(0.0, |l| l.x1 - l.x0);
    // In a cell its width is known.
    let whole = if block.cell.is_some() { widest < 0.78 * (block.right - block.left) } else { widest < 0.6 * (block.right - block.left) && last >= widest };
    if block.align == Align::Left && !block.back && whole && block.right - line.x1 > wide + 0.6 * line.size {
        return true;
    }
    let room = if matches!(block.align, Align::Center | Align::Right) { room.min(widest - (line.x1 - line.x0)) } else { room };
    room > wide + 0.6 * line.size
}

impl Block {
    #[must_use]
    pub fn text(&self) -> String {
        let mut out = String::new();
        for line in &self.lines {
            for w in &line.words {
                if out.ends_with('\u{ad}') {
                    out.pop();
                } else if !out.is_empty() && !w.close {
                    out.push(' ');
                }
                let text = w.text();
                if w.cut {
                    out.push_str(text.trim_end_matches(hyphen));
                    out.push('\u{ad}');
                } else {
                    out.push_str(&text);
                }
            }
        }
        out.trim_end_matches('\u{ad}').to_owned()
    }

    /// Its box along and across its lines.
    #[must_use]
    pub fn frame(&self) -> Area {
        let all = self.lines.iter().map(|l| [l.x0, l.y - 0.25 * l.size, l.x1, l.y + 0.8 * l.size]);
        all.reduce(joined).unwrap_or([0.0; 4])
    }

    /// A place in the block on the page.
    #[must_use]
    pub fn place(&self, x: f64, y: f64) -> (f64, f64) {
        unturned(self.turn, x, y)
    }

    #[must_use]
    pub fn area(&self) -> Area {
        page_box(self.turn, self.frame())
    }
}

#[must_use]
pub fn turned((c, s): (f64, f64), x: f64, y: f64) -> (f64, f64) {
    (x * c + y * s, y * c - x * s)
}

#[must_use]
pub fn unturned((c, s): (f64, f64), x: f64, y: f64) -> (f64, f64) {
    (x * c - y * s, x * s + y * c)
}

#[must_use]
pub fn page_box(turn: (f64, f64), a: Area) -> Area {
    crate::edit::trace::boxed([turn.0, turn.1, -turn.1, turn.0, 0.0, 0.0], a)
}

pub struct Layout {
    pub trace: Trace,
    pub blocks: Vec<Block>,
    /// How the page's fonts store Nepali, for the ones from before Unicode.
    pub old: Vec<Option<Keys>>,
    /// The signs that those fonts have in their own places.
    signs: Vec<Rc<str>>,
    /// What the fonts for Hindi from before Unicode draw.
    hindi: Vec<Option<&'static akruti::Layout>>,
}

impl Layout {
    /// Whether a font for Hindi from before Unicode is one that can be read.
    pub(crate) fn reads(&self, font: usize) -> bool {
        self.hindi[font].is_some()
    }

    /// The name of the file's font `id` as a person knows it: "Times New Roman" of "ABCDEF+TimesNewRomanPS-BoldMT".
    #[must_use]
    pub fn font_name(&self, doc: &Doc, id: u32) -> Option<String> {
        let used = self.trace.fonts.iter().find(|f| f.resource.id().is_some_and(|i| i.0 == id))?;
        let raw = crate::edit::pen::plain_name(doc, &used.resource);
        let name = raw.split(['-', ',']).next()?.trim_end_matches("MT").trim_end_matches("PS");
        let mut out = String::new();
        let mut last = ' ';
        for c in name.chars() {
            if c.is_uppercase() && last.is_lowercase() {
                out.push(' ');
            }
            out.push(if c == '_' { ' ' } else { c });
            last = c;
        }
        (!out.trim().is_empty()).then_some(out)
    }
}

pub(crate) fn hyphen(c: char) -> bool {
    matches!(c, '-' | '\u{ad}' | '\u{2010}')
}

pub(crate) fn right_to_left(c: char) -> bool {
    matches!(u32::from(c), 0x0590..=0x08ff | 0xfb1d..=0xfdff | 0xfe70..=0xfeff | 0x10800..=0x10fff | 0x1e800..=0x1efff)
}

/// Letters that take a line break on each side.
pub(crate) fn ideograph(c: char) -> bool {
    matches!(u32::from(c), 0x2e80..=0x2fdf | 0x3040..=0x30ff | 0x3400..=0x4dbf | 0x4e00..=0x9fff | 0xf900..=0xfaff | 0x2_0000..=0x3_ffff)
}

/// Scripts of South and Southeast Asia, whose letters join in syllables.
pub(crate) fn syllabic(c: char) -> bool {
    matches!(u32::from(c), 0x0900..=0x0dff | 0x0e00..=0x109f | 0x1780..=0x17ff | 0xa8e0..=0xa8ff)
}

/// A vowel sign that is drawn before the letter it is said after.
fn drawn_first(c: char) -> bool {
    matches!(u32::from(c), 0x093f | 0x09bf | 0x09c7 | 0x09c8 | 0x0a3f | 0x0abf | 0x0b47 | 0x0bc6..=0x0bc8 | 0x0d46..=0x0d48)
}

fn halant(c: char) -> bool {
    matches!(u32::from(c), 0x094d | 0x09cd | 0x0a4d | 0x0acd | 0x0b4d | 0x0bcd | 0x0c4d | 0x0ccd | 0x0d4d)
}

fn mark(c: char) -> bool {
    use glib::{Unichar, UnicodeType};
    matches!(c.unicode_type(), UnicodeType::NonSpacingMark | UnicodeType::SpacingMark)
}

/// Which fonts of the page are for Hindi from before Unicode, and what they draw.
fn hindi(doc: &Doc, page: &Page, trace: &Trace) -> Vec<Option<&'static akruti::Layout>> {
    let said: Vec<char> = trace.glyphs.iter().filter_map(|g| trace.fonts[g.font].font.says(g.code)?.chars().next()).collect();
    let named = trace.fonts.iter().any(|f| akruti::may_be(&f.font.face.family, &['a']));
    if !named && !akruti::may_be("", &said) {
        return vec![None; trace.fonts.len()];
    }
    let letters = crate::letters::letters(doc, page);
    let known = akruti::layouts(doc, &letters);
    trace.fonts.iter().map(|f| {
        let id = f.resource.id()?;
        letters.fonts.iter().zip(&known).find(|(l, _)| l.resource.id() == Some(id)).and_then(|(_, known)| *known)
    }).collect()
}

/// Reads the page.
#[must_use]
pub fn read(doc: &Doc, page: &Page) -> Layout {
    let trace = trace(doc, page);
    let old: Vec<Option<Keys>> = trace.fonts.iter().map(|f| f.resource.id().and_then(|id| doc.old_font(id))).collect();
    let signs = trace.fonts.iter().zip(&old).map(|(f, old)| f.resource.id().filter(|_| old.is_some()).map(|id| doc.old_signs(id)).unwrap_or_default()).collect();
    let hindi = hindi(doc, page, &trace);
    let mut out = Layout { trace, blocks: Vec::new(), old, signs, hindi };
    let letters = out.letters();
    let owners = Owners::read(doc, page, &out.trace);
    let mut turns: Vec<((f64, f64), Vec<Letter>)> = Vec::new();
    for (turn, letter) in letters {
        match turns.iter_mut().find(|(t, _)| (t.0 - turn.0).abs() + (t.1 - turn.1).abs() < 0.002) {
            Some((_, held)) => held.push(letter),
            None => turns.push((turn, vec![letter])),
        }
    }
    for (turn, mut held) in turns {
        // The places were made along each letter's own turn; now along the one they share.
        for l in &mut held {
            let m = out.trace.glyphs[l.glyphs[0]].m;
            let (x, y) = turned(turn, m[4], m[5]);
            (l.x1, l.x0, l.y) = (l.x1 - l.x0 + x, x, y);
        }
        let rules = Rules::of(&out.trace, turn);
        let lines = lines(&out.trace, held, &rules, &owners);
        out.blocks.extend(blocks(&out.trace, lines, &rules, &owners, turn));
    }
    out
}

impl Layout {
    fn upright(m: &[f64; 6]) -> Option<(f64, f64)> {
        let long = m[0].hypot(m[1]);
        let straight = m[0] * m[3] - m[1] * m[2] > 0.0;
        // Rounded, so that letters of one line share it.
        (long > 0.0 && straight).then(|| ((m[0] / long * 1e4).round() / 1e4, (m[1] / long * 1e4).round() / 1e4))
    }

    /// Every letter that shows, each with its turn, in the order of the contents.
    fn letters(&self) -> Vec<((f64, f64), Letter)> {
        let t = &self.trace;
        let mut out: Vec<((f64, f64), Letter)> = Vec::new();
        let shows = |g: &crate::edit::trace::Glyph| {
            let s = &t.shows[g.show];
            !matches!(s.mode, 3 | 7) && g.size() >= 1.5 && !t.fonts[g.font].font.down && {
                let (x, y) = (g.m[4] + g.wide / 2.0 * g.m[0] / g.m[0].hypot(g.m[1]).max(1e-9), g.m[5]);
                let c = &s.clip;
                let slack = g.size();
                x > c[0] - slack && x < c[2] + slack && y > c[1] - slack && y < c[3] + slack
            }
        };
        // A space that is taken back before the next letter parts nothing.
        let void = |i: usize| {
            let g = &t.glyphs[i];
            g.wide > 0.0 && t.fonts[g.font].font.says(g.code).is_some_and(|s| !s.is_empty() && s.trim().is_empty())
                && t.glyphs.get(i + 1).is_some_and(|n| (n.m[4] - g.m[4]).hypot(n.m[5] - g.m[5]) < 0.15 * g.wide)
        };
        // A letter drawn once more right beside itself, for a shadow or for weight, is none of its own.
        let again = |i: usize| {
            let Some((a, b)) = i.checked_sub(1).map(|j| (&t.glyphs[j], &t.glyphs[i])) else { return false };
            a.font == b.font && a.code == b.code && b.wide > 0.0 && (a.size() - b.size()).abs() < 0.01 * a.size()
                && (a.m[4] - b.m[4]).abs() < (0.12 * a.size()).min(0.5 * b.wide) && (a.m[5] - b.m[5]).abs() < 0.12 * a.size()
        };
        let mut skipped: Vec<usize> = Vec::new();
        let mut i = 0;
        while i < t.glyphs.len() {
            let g = &t.glyphs[i];
            if void(i) {
                i += 1;
                continue;
            }
            let Some(turn) = Self::upright(&g.m).filter(|_| shows(g)) else {
                i += 1;
                continue;
            };
            let place = |i: usize| turned(turn, t.glyphs[i].m[4], t.glyphs[i].m[5]);
            let letter = |text: String, range: std::ops::Range<usize>| {
                let (x0, y) = place(range.start);
                let x1 = range.clone().map(|i| place(i).0 + t.glyphs[i].wide).fold(x0, f64::max);
                Letter { text, glyphs: range.collect(), x0, x1, y, size: g.size() }
            };
            // What the file says its letters are, where that is one syllable.
            if let Some(tag) = t.told(g) {
                let says = t.tags[tag].says.as_deref().unwrap_or_default();
                let end = (i..t.glyphs.len()).find(|&j| t.told(&t.glyphs[j]) != Some(tag)).unwrap_or(t.glyphs.len());
                let unsaid = (i..end).any(|j| t.fonts[t.glyphs[j].font].font.says(t.glyphs[j].code).is_none());
                let one = says.graphemes(true).count() == 1 || unsaid || says.chars().any(|c| syllabic(c) || right_to_left(c));
                let flat = (i..end).all(|j| (place(j).1 - place(i).1).abs() < 1.2 * g.size() && Self::upright(&t.glyphs[j].m) == Some(turn));
                // Some files say of the first glyph what the whole syllable is, and the rest again.
                let sure = (i..end).all(|j| t.fonts[t.glyphs[j].font].font.sure);
                // Codes of a font from before Unicode, told once more as they are.
                let coded = (self.old[g.font].is_some() || self.hindi[g.font].is_some()) && !says.chars().any(syllabic);
                if one && flat && !sure && !coded && !says.is_empty() && !says.trim().contains(char::is_whitespace) && end - i <= 24 {
                    out.push((turn, letter(says.trim().to_owned(), i..end)));
                    i = end;
                    continue;
                }
            }
            // The letter that a glyph of such a font stands for on a keyboard.
            let key = |j: usize| t.fonts[t.glyphs[j].font].font.says(t.glyphs[j].code).and_then(|s| s.chars().next());
            if let Some(hindi) = self.hindi[g.font]
                && key(i).is_some_and(|c| hindi.draws(c).is_some())
            {
                let mut end = i + 1;
                let mut held = vec![i];
                while end < t.glyphs.len() && self.hindi[t.glyphs[end].font].is_some_and(|h| std::ptr::eq(h, hindi)) && Self::upright(&t.glyphs[end].m) == Some(turn) {
                    if void(end) || again(end) {
                        if again(end) { skipped.push(end); }
                        end += 1;
                        continue;
                    }
                    let last = held[held.len() - 1];
                    let (a, b) = (place(last), place(end));
                    let near = (a.1 - b.1).abs() < 0.05 * g.size() && b.0 - (a.0 + t.glyphs[last].wide) < 0.12 * g.size() && b.0 > a.0 - g.size();
                    if !near || key(end).is_none_or(|c| hindi.draws(c).is_none()) {
                        break;
                    }
                    held.push(end);
                    end += 1;
                }
                let read = hindi.read(held.iter().filter_map(|&j| key(j)));
                let mut taken: HashSet<usize> = HashSet::new();
                for (n, one) in read.iter().enumerate() {
                    let glyphs: Vec<usize> = one.glyphs.iter().map(|k| held[*k]).collect();
                    let (Some(first), Some(last)) = (glyphs.iter().min(), glyphs.iter().max()) else { continue };
                    taken.extend(&glyphs);
                    let mut one = letter(one.text.clone(), *first..last + 1);
                    one.glyphs = glyphs;
                    one.glyphs.sort_unstable();
                    // Codes that draw nothing that can be read go with the last.
                    if n + 1 == read.len() {
                        one.glyphs.extend(held.iter().filter(|j| !taken.contains(j)));
                    }
                    out.push((turn, one));
                }
                i = end;
                continue;
            }
            if let Some(keys) = self.old[g.font] {
                // Codes in a row are read together.
                let font = &t.fonts[g.font].font;
                let mut end = i + 1;
                let mut held = vec![i];
                while end < t.glyphs.len() && t.glyphs[end].font == g.font && Self::upright(&t.glyphs[end].m) == Some(turn) {
                    if void(end) || again(end) {
                        if again(end) { skipped.push(end); }
                        end += 1;
                        continue;
                    }
                    let last = held[held.len() - 1];
                    let (a, b) = (place(last), place(end));
                    if (a.1 - b.1).abs() > 0.05 * g.size() || b.0 - (a.0 + t.glyphs[last].wide) > 0.12 * g.size() || b.0 < a.0 - g.size() {
                        break;
                    }
                    held.push(end);
                    end += 1;
                }
                // One letter to a code, whatever the file says it is.
                let codes: Vec<char> = held.iter().map(|&j| font.says(t.glyphs[j].code).and_then(|s| s.chars().next()).unwrap_or('\u{fffd}')).collect();
                legacy::parted(&codes, keys, &self.signs[g.font], |shown, range| {
                    if !range.is_empty() {
                        out.push((turn, letter(shown.to_owned(), held[range.start]..held[range.end - 1] + 1)));
                    }
                });
                i = end;
                continue;
            }
            let says = t.fonts[g.font].font.says(g.code).unwrap_or("\u{fffd}");
            let says = if says.chars().any(|c| matches!(u32::from(c), 0xfb00..=0xfdff | 0xfe70..=0xfeff)) {
                glib::normalize(says, glib::NormalizeMode::All).to_string()
            } else {
                says.replace(['\u{a0}', '\u{202f}', '\t', '\r', '\n'], " ")
            };
            out.push((turn, letter(says, i..i + 1)));
            i += 1;
        }
        if !skipped.is_empty() {
            // Whoever takes a letter away takes its shadow too.
            let mut of: HashMap<usize, usize> = out.iter().enumerate().flat_map(|(n, (_, l))| l.glyphs.iter().map(move |g| (*g, n))).collect();
            for g in skipped {
                if let Some(n) = of.get(&(g - 1)).copied()
                    && of.insert(g, n) != Some(n)
                {
                    out[n].1.glyphs.push(g);
                }
            }
        }
        out
    }

    /// The block at a point of the page, and the nearest when it is close to one.
    #[must_use]
    pub fn block_at(&self, x: f64, y: f64) -> Option<usize> {
        const REACH: f64 = 4.0;
        let far = |b: &Block| {
            let (x, y) = turned(b.turn, x, y);
            let lines = b.lines.iter().map(|l| {
                let a = [l.x0, l.y - 0.28 * l.size, l.x1, l.y + 0.85 * l.size];
                (a[0] - x).max(x - a[2]).max(0.0) + (a[1] - y).max(y - a[3]).max(0.0)
            });
            // Between two of its lines is in it.
            let f = b.frame();
            let inside = (x >= f[0] && x <= f[2] && y >= f[1] && y <= f[3]).then_some(REACH / 2.0);
            lines.chain(inside).fold(f64::MAX, f64::min)
        };
        let nearest = self.blocks.iter().enumerate().map(|(i, b)| (i, far(b))).min_by(|a, b| a.1.total_cmp(&b.1))?;
        (nearest.1 <= REACH).then_some(nearest.0)
    }
}

/// Which element of the document's structure each letter is of, when the document has one.
#[derive(Default)]
struct Owners {
    of: HashMap<i64, Id>,
    /// The boxes of links and where each leads.
    links: Vec<(Area, Obj)>,
}

/// The kinds of element that hold whole lines.
const BLOCKS: [&str; 17] =
    ["P", "H", "H1", "H2", "H3", "H4", "H5", "H6", "TD", "TH", "LI", "LBody", "Lbl", "Caption", "BlockQuote", "TOCI", "Title"];

impl Owners {
    fn read(doc: &Doc, page: &Page, trace: &Trace) -> Self {
        let mut out = Self::default();
        let Some(dict) = doc.get(page.id).dict().cloned() else { return out };
        for link in doc.at(&dict, "Annots").array().unwrap_or_default().iter().map(|a| doc.resolve(a)) {
            let Some(d) = link.dict().filter(|d| doc.at(d, "Subtype").name() == Some(b"Link")) else { continue };
            if let Ok(r) = Area::try_from(doc.numbers_at(d, "Rect")) {
                let to = if d.get("A").is_some() { doc.at(d, "A") } else { doc.at(d, "Dest") };
                out.links.push(([r[0].min(r[2]), r[1].min(r[3]), r[0].max(r[2]), r[1].max(r[3])], to));
            }
        }
        let Some(number) = doc.at(&dict, "StructParents").int() else { return out };
        if !trace.tags.iter().any(|t| t.number.is_some()) {
            return out;
        }
        let tree = doc.dict_at(&doc.dict_at(&doc.root(), "StructTreeRoot"), "ParentTree");
        let Some(found) = in_tree(doc, &tree, number, 0) else { return out };
        let roles = doc.dict_at(&doc.dict_at(&doc.root(), "StructTreeRoot"), "RoleMap");
        for (i, element) in (0..).zip(found.array().unwrap_or_default()) {
            let Some(mut id) = element.id() else { continue };
            // Up from a span or a link to the block it stands in.
            for _ in 0..16 {
                let object = doc.get(id);
                let Some(d) = object.dict() else { break };
                let own = doc.at(d, "S").name().map(|n| String::from_utf8_lossy(n).into_owned()).unwrap_or_default();
                let role = doc.at(&roles, &own).name().map_or(own, |n| String::from_utf8_lossy(n).into_owned());
                if BLOCKS.contains(&role.as_str()) {
                    out.of.insert(i, id);
                    break;
                }
                match d.get("P").and_then(Obj::id) {
                    Some(above) => id = above,
                    None => break,
                }
            }
        }
        out
    }

    fn of(&self, trace: &Trace, letter: &Letter) -> Option<Id> {
        let (scope, number) = trace.number(&trace.glyphs[letter.glyphs[0]])?;
        (scope == 0).then(|| self.of.get(&number).copied()).flatten()
    }

    /// Where a line leads when nearly all of it is one link.
    fn leads(&self, turn: (f64, f64), line: &Line) -> Option<&Obj> {
        let a = page_box(turn, [line.x0, line.y, line.x1, line.y + 0.5 * line.size]);
        let size = |a: &Area| (a[2] - a[0]).max(0.0) * (a[3] - a[1]).max(0.0);
        self.links.iter().find(|(l, _)| size(&[a[0].max(l[0]), a[1].max(l[1]), a[2].min(l[2]), a[3].min(l[3])]) > 0.7 * size(&a)).map(|l| &l.1)
    }

    fn line(&self, trace: &Trace, line: &Line) -> Option<Id> {
        line.letters().find_map(|l| self.of(trace, l))
    }
}

/// A value in a number tree.
fn in_tree(doc: &Doc, node: &Dict, number: i64, depth: usize) -> Option<Obj> {
    if depth > 24 {
        return None;
    }
    if let Some(all) = doc.at(node, "Nums").array() {
        return all.chunks_exact(2).find(|p| p[0].int() == Some(number)).map(|p| doc.resolve(&p[1]));
    }
    for kid in doc.at(node, "Kids").array()? {
        let kid = doc.resolve(kid);
        let Some(kid) = kid.dict() else { continue };
        let limits = doc.numbers_at(kid, "Limits");
        #[allow(clippy::cast_precision_loss)]
        let within = limits.len() != 2 || (limits[0] <= number as f64 && number as f64 <= limits[1]);
        if within && let Some(found) = in_tree(doc, kid, number, depth + 1) {
            return Some(found);
        }
    }
    None
}

/// The straight lines of a page, along and across one direction.
#[derive(Default)]
pub(crate) struct Rules {
    /// from, to, at.
    pub flat: Vec<(f64, f64, f64)>,
    pub upright: Vec<(f64, f64, f64)>,
    /// The upright ones that are lines of their own, and no edges of boxes.
    drawn: Vec<(f64, f64, f64)>,
}

impl Rules {
    pub fn of(trace: &Trace, turn: (f64, f64)) -> Self {
        const THIN: f64 = 2.6;
        let mut out = Self::default();
        let quarter = turn.0.abs() < 0.01 || turn.1.abs() < 0.01;
        if !quarter {
            return out;
        }
        let whole = page_box((turn.0, -turn.1), trace.page.area);
        // Painted in the colour of a larger box around it, a box shows no edges.
        const MOST: usize = 4000;
        let painted: Vec<(Option<u32>, Area)> = trace.shapes.iter().filter(|s| !s.curved && s.fill.is_some() && s.parts.len() == 1).map(|s| (s.fill, s.area)).take(MOST).collect();
        let hidden = |s: &crate::edit::trace::Shape| {
            let a = s.area;
            s.fill.is_some() && s.stroke.is_none() && s.parts.len() == 1 && painted.iter().any(|(fill, o)| *fill == s.fill && o[0] < a[0] - 1.0 && o[1] < a[1] - 1.0 && o[2] > a[2] + 1.0 && o[3] > a[3] + 1.0)
        };
        // A colour behind the words of a line is no box that they stand in.
        let mut letters: Vec<(f64, f64, f64, f64)> = trace.glyphs.iter().map(|g| { let (x, y) = turned(turn, g.m[4], g.m[5]); (y, x, x + g.wide, g.size()) }).collect();
        letters.sort_by(|a, b| a.0.total_cmp(&b.0));
        let behind = |s: &crate::edit::trace::Shape, p: &Area| {
            let high = p[3] - p[1];
            if s.fill.is_none() || s.stroke.is_some() || !(5.0..60.0).contains(&high) {
                return false;
            }
            let from = letters.partition_point(|l| l.0 < p[1]);
            let mine = letters[from..].iter().take_while(|l| l.0 < p[3]).filter(|l| l.1 > p[0] - 1.0 && l.2 < p[2] + 1.0 && (0.95..1.6).contains(&(high / l.3)));
            let (x0, x1, size) = mine.fold((f64::MAX, f64::MIN, 0.0_f64), |n, l| (n.0.min(l.1), n.1.max(l.2), n.2.max(l.3)));
            x0 - p[0] < 0.7 && p[2] - x1 < 0.4 * size
        };
        for shape in trace.shapes.iter().filter(|s| (!s.curved || s.round) && !hidden(s)) {
            for part in &shape.parts {
                let p = page_box((turn.0, -turn.1), *part);
                let (w, h) = (p[2] - p[0], p[3] - p[1]);
                if behind(shape, &p) {
                    continue;
                }
                if h <= THIN && w > 8.0 {
                    out.flat.push((p[0], p[2], f64::midpoint(p[1], p[3])));
                } else if w <= THIN && h > 5.0 {
                    out.upright.push((p[1], p[3], f64::midpoint(p[0], p[2])));
                    out.drawn.push((p[1], p[3], f64::midpoint(p[0], p[2])));
                } else if w > 8.0 && h > 5.0 && (w < 0.92 * (whole[2] - whole[0]) || h < 0.92 * (whole[3] - whole[1])) {
                    // The edges of a box, painted or drawn.
                    out.flat.extend([(p[0], p[2], p[1]), (p[0], p[2], p[3])]);
                    out.upright.extend([(p[1], p[3], p[0]), (p[1], p[3], p[2])]);
                }
            }
        }
        out.flat.sort_by(|a, b| a.2.total_cmp(&b.2));
        out.upright.sort_by(|a, b| a.2.total_cmp(&b.2));
        out
    }

    /// A line that stands between two places of one line of text.
    fn parts(&self, x0: f64, x1: f64, y: f64, size: f64) -> bool {
        self.upright.iter().any(|(from, to, at)| *at > x0 - 0.1 * size && *at < x1 + 0.1 * size && *from < y + 0.1 * size && *to > y + 0.4 * size)
    }

    /// A line under `above` that ends what it is part of: more than the underline of some words.
    fn ends(&self, above: &Line, below: &Line) -> bool {
        let (x0, x1) = (above.x0.max(below.x0), above.x1.min(below.x1));
        self.flat.iter().any(|(from, to, at)| {
            let between = *at < above.y - 0.02 * above.size && *at > below.y + 0.55 * below.size;
            let covers = *from < x0 + 1.0 && *to > x1 - 1.0;
            let under = above.y - at < 0.3 * above.size && *from > above.x0 - 2.0 && *to < above.x1 + 2.0;
            between && covers && !under
        })
    }

    /// Between the two lines one upright line of a table ends and the next begins: a program draws them row by row.
    fn steps(&self, above: &Line, below: &Line) -> bool {
        let size = above.size;
        let near = |r: &&(f64, f64, f64)| r.2 > above.x0.min(below.x0) - 6.0 * size && r.2 < above.x1.max(below.x1) + 6.0 * size;
        let between = |y: f64| y < above.y - 0.02 * size && y > below.y + 0.55 * size;
        self.drawn.iter().filter(near).filter(|r| between(r.0) && r.1 > above.y + 0.4 * size && r.1 < above.y + 2.0 * size).any(|r| {
            self.drawn.iter().filter(near).any(|o| (o.2 - r.2).abs() < 0.3 && (o.1 - r.0).abs() < 1.0 && o.0 < below.y + 0.1 * size)
        })
    }

    /// The box drawn around a place, each side as far as lines are there.
    pub fn around(&self, a: Area) -> Option<Area> {
        let (w, h) = (a[2] - a[0], a[3] - a[1]);
        let mid = (f64::midpoint(a[0], a[2]), f64::midpoint(a[1], a[3]));
        let level = |r: &&(f64, f64, f64)| r.0 <= mid.1 - 0.2 * h && r.1 >= mid.1 + 0.2 * h;
        let across = |r: &&(f64, f64, f64)| r.0 <= mid.0 - 0.2 * w && r.1 >= mid.0 + 0.2 * w;
        let slack = 1.5;
        let left = self.upright.iter().filter(level).map(|r| r.2).filter(|x| *x <= a[0] + slack).fold(f64::MIN, f64::max);
        let right = self.upright.iter().filter(level).map(|r| r.2).filter(|x| *x >= a[2] - slack).fold(f64::MAX, f64::min);
        let bottom = self.flat.iter().filter(across).map(|r| r.2).filter(|y| *y <= a[1] + 0.12 * h.min(20.0) + slack).fold(f64::MIN, f64::max);
        let top = self.flat.iter().filter(across).map(|r| r.2).filter(|y| *y >= a[3] - 0.25 * h.min(20.0) - slack).fold(f64::MAX, f64::min);
        (left > f64::MIN && right < f64::MAX && bottom > f64::MIN && top < f64::MAX).then_some([left, bottom, right, top])
    }
}

fn blank(l: &Letter) -> bool {
    l.text.trim().is_empty()
}

/// The size most of the letters have.
fn usual(letters: &[Letter]) -> f64 {
    #[allow(clippy::cast_possible_truncation)]
    let key = |l: &Letter| (l.size * 20.0).round() as i64;
    let mut count: HashMap<i64, usize> = HashMap::new();
    for l in letters.iter().filter(|l| !blank(l)) {
        *count.entry(key(l)).or_default() += l.text.chars().count();
    }
    #[allow(clippy::cast_precision_loss)]
    count.into_iter().max_by_key(|(size, n)| (*n, *size)).map_or_else(|| letters.first().map_or(1.0, |l| l.size), |(size, _)| size as f64 / 20.0)
}

/// Letters drawn again on or right beside themselves, for weight or a shadow, go with the first.
fn twins(letters: Vec<Letter>) -> Vec<Letter> {
    let mut out: Vec<Letter> = Vec::with_capacity(letters.len());
    let mut near: HashMap<(i64, i64), Vec<usize>> = HashMap::new();
    for l in letters {
        #[allow(clippy::cast_possible_truncation)]
        let key = ((l.x0 / 4.0).floor() as i64, (l.y / 4.0).floor() as i64);
        let twin = (-1..=1).flat_map(|dx| (-1..=1).map(move |dy| (key.0 + dx, key.1 + dy))).filter_map(|k| near.get(&k)).flatten().copied().find(|&i: &usize| {
            let o: &Letter = &out[i];
            !blank(&l) && o.text == l.text && (o.size - l.size).abs() < 0.03 * l.size && (o.x0 - l.x0).abs() < 0.12 * l.size && (o.y - l.y).abs() < 0.12 * l.size
        });
        if let Some(i) = twin {
            out[i].glyphs.extend(l.glyphs);
        } else {
            near.entry(key).or_default().push(out.len());
            out.push(l);
        }
    }
    out
}

/// A letter in a circle of its own is one sign.
fn circled(letters: Vec<Letter>) -> Vec<Letter> {
    let round = |l: &Letter| matches!(l.text.as_str(), "◯" | "○");
    let sign = |l: &Letter| match l.text.as_str() { "c" | "C" => "©", "r" | "R" => "®", "p" | "P" => "℗", _ => "" };
    let mut out: Vec<Letter> = Vec::with_capacity(letters.len());
    for l in letters {
        let Some(o) = out.last_mut() else {
            out.push(l);
            continue;
        };
        let (circle, inner) = if round(&l) { (&l, &*o) } else { (&*o, &l) };
        let near = 0.1 * circle.size;
        let held = round(circle) && circle.x0 <= inner.x0 + near && circle.x1 >= inner.x1 - near && (circle.y - inner.y).abs() < 0.5 * circle.size;
        if held && !sign(inner).is_empty() {
            let glyphs = [inner.glyphs.as_slice(), &circle.glyphs].concat();
            // As large as the circle is, on the line of the letter.
            *o = Letter { text: sign(inner).into(), glyphs, x0: circle.x0, x1: circle.x1, y: inner.y, size: inner.size };
        } else {
            out.push(l);
        }
    }
    out
}

/// A row of letters with one baseline, left to right.
type Row = Vec<Letter>;

fn from(row: &Row) -> f64 {
    row.first().map_or(0.0, |l| l.x0)
}

fn to(row: &Row) -> f64 {
    row.iter().map(|l| l.x1).fold(f64::MIN, f64::max)
}

#[allow(clippy::too_many_lines)] // one pass after the other over the same rows
fn lines(trace: &Trace, letters: Vec<Letter>, rules: &Rules, owners: &Owners) -> Vec<Line> {
    let mut letters = circled(twins(letters));
    letters.sort_by(|a, b| b.y.total_cmp(&a.y));
    let mut rows: Vec<Row> = Vec::new();
    for l in letters {
        match rows.last_mut() {
            Some(row) if (row[0].y - l.y).abs() < 0.06 * l.size.min(row[0].size) => row.push(l),
            _ => rows.push(vec![l]),
        }
    }
    for row in &mut rows {
        // A sign without room of its own stays behind its letter.
        row.sort_by(|a, b| a.x0.total_cmp(&b.x0));
        settle(row);
    }
    // By height, to look at the lines above and below a gap.
    let mut bands: HashMap<i64, Vec<(f64, f64, f64, f64)>> = HashMap::new();
    #[allow(clippy::cast_possible_truncation)]
    let band = |y: f64| (y / 40.0).floor() as i64;
    for l in rows.iter().flatten().filter(|l| !blank(l)) {
        bands.entry(band(l.y)).or_default().push((l.x0, l.x1, l.y, l.size));
    }
    // Nothing of the lines around reaches over the middle of the gap: a space between columns.
    let gutter = |x0: f64, x1: f64, y: f64, size: f64| {
        let middle = f64::midpoint(x0, x1);
        let mut over: HashSet<i64> = HashSet::new();
        for b in -1..=1 {
            for (a, z, at, s) in bands.get(&(band(y) + b)).into_iter().flatten() {
                let away = (at - y).abs();
                if *a < middle - 0.05 * size && middle + 0.05 * size < *z && away > 0.5 * size && away < 3.4 * size && *s > 0.8 * size && *s < 1.25 * size {
                    #[allow(clippy::cast_possible_truncation)]
                    over.insert(at.round() as i64);
                }
            }
        }
        over.len() < 2
    };
    // A small raised sign in the gap, as the number of a note, ties the line together.
    let tied = |x0: f64, x1: f64, y: f64, size: f64| {
        let mut held: Vec<(f64, f64)> = (-1..=1)
            .filter_map(|b| bands.get(&(band(y) + b)))
            .flatten()
            .filter(|(a, z, at, s)| *a > x0 - 0.3 * size && *z < x1 + 0.3 * size && *s < 0.85 * size && (at - y).abs() > 0.05 * size && at - y < 0.62 * size && y - at < 0.3 * size)
            .map(|(a, z, ..)| (*a, *z))
            .collect();
        held.sort_by(|a, b| a.0.total_cmp(&b.0));
        let mut end = x0;
        !held.is_empty() && held.iter().chain([&(x1, x1)]).all(|(a, z)| {
            let near = a - end < 0.7 * size;
            end = z.max(end);
            near
        })
    };
    let ink = |row: &Row| row.iter().rposition(|l| !blank(l));
    let mut parts: Vec<Row> = Vec::new();
    for row in rows {
        // Spaces this wide that are no gutter: the line was pulled apart to fill its width.
        let mut loose: Vec<f64> = Vec::new();
        let mut before: Option<&Letter> = None;
        for l in row.iter().filter(|l| !blank(l)) {
            if let Some(last) = before
                && l.x0 - last.x1 > 1.1 * l.size && !gutter(last.x1, l.x0, l.y, l.size)
            {
                loose.push(l.x0 - last.x1);
            }
            before = Some(l);
        }
        let loose = if loose.len() > 1 { 1.25 * loose.iter().copied().fold(0.0, f64::max) } else { 0.0 };
        let mut now: Row = Vec::new();
        for l in row {
            if let Some(last) = ink(&now).map(|i| &now[i])
                && !blank(&l)
            {
                let gap = l.x0 - last.x1;
                let size = l.size.max(last.size);
                let far = gap > 1.25 * size && (gap > 3.0 * size || (gap > loose && gutter(last.x1, l.x0, l.y, l.size))) && !tied(last.x1, l.x0, l.y, size);
                let ruled = gap > 0.15 * size && rules.parts(last.x1, l.x0, l.y, l.size);
                let other = gap > 0.4 * size && matches!((owners.of(trace, last), owners.of(trace, &l)), (Some(a), Some(b)) if a != b);
                let (a, b) = (&trace.glyphs[last.glyphs[0]], &trace.glyphs[l.glyphs[0]]);
                let unlike = gap > 0.6 * size && (l.size - last.size).abs() > 0.06 * size && (l.y - last.y).abs() < 0.05 * size
                    && a.font != b.font && trace.shows[a.show].ink.rgb != trace.shows[b.show].ink.rgb;
                if far || ruled || other || unlike || gap < -1.5 * size {
                    parts.push(std::mem::take(&mut now));
                }
            }
            now.push(l);
        }
        parts.push(now);
    }
    // Where many lines start at one place, a line that has a gap before it there is two.
    #[allow(clippy::cast_possible_truncation)]
    let place = |x: f64| x.round() as i64;
    let mut starts: HashMap<i64, usize> = HashMap::new();
    for row in parts.iter().filter(|r| r.len() > 8) {
        *starts.entry(place(from(row))).or_default() += 1;
    }
    let mut rows: Vec<Row> = Vec::new();
    for row in parts {
        let mut now: Row = Vec::new();
        let start = from(&row);
        for l in row {
            if let Some(last) = ink(&now).map(|i| &now[i])
                && now.len() > 1 && !blank(&l) && l.x0 - start > 60.0
                && (-1..=1).filter_map(|d| starts.get(&(place(l.x0) + d))).max().is_some_and(|n| l.x0 - last.x1 > if *n >= 6 { 0.4 } else { 0.75 } * l.size && *n >= 4)
                && gutter(last.x1, l.x0, l.y, l.size)
            {
                rows.push(std::mem::take(&mut now));
            }
            now.push(l);
        }
        rows.push(now);
    }
    for row in &mut rows {
        while row.last().is_some_and(blank) {
            row.pop();
        }
        let first = row.iter().position(|l| !blank(l)).unwrap_or(row.len());
        row.drain(..first);
    }
    rows.retain(|r| !r.is_empty());
    let rows = small(rows);
    rows.into_iter().map(line).collect()
}

/// Raised and lowered small letters go into the line they touch, and marks drawn on another height onto theirs.
fn small(rows: Vec<Row>) -> Vec<Row> {
    let mut hosts: Vec<(usize, f64, f64, f64, f64)> =
        rows.iter().enumerate().filter(|(_, r)| r.len() > 1).map(|(i, r)| (i, from(r), to(r), r[0].y, usual(r))).collect();
    hosts.sort_by(|a, b| b.4.total_cmp(&a.4));
    let mut into: HashMap<usize, usize> = HashMap::new();
    for (i, row) in rows.iter().enumerate().filter(|(_, r)| r.len() <= 16) {
        let (x0, x1, y, size) = (from(row), to(row), row[0].y, usual(row));
        let marks = row.iter().all(|l| l.text.chars().all(mark));
        for (h, a, z, at, s) in &hosts {
            let away = (y - at).abs();
            let raised = size < 0.85 * s && away > 0.05 * s && away < 0.62 * s;
            let over = marks && away < 0.9 * s;
            if *h == i || !(raised || over) || x0 < a - 1.0 || x0 > z + 0.3 * s || into.contains_key(h) {
                continue;
            }
            let free = marks || !rows[*h].iter().any(|l| !blank(l) && l.x0 + 0.2 * (l.x1 - l.x0) < x1 && x0 < l.x0 + 0.8 * (l.x1 - l.x0));
            if free {
                into.insert(i, *h);
                break;
            }
        }
    }
    let mut out: Vec<Option<Row>> = rows.into_iter().map(Some).collect();
    for (from, to) in into {
        if let Some(letters) = out[from].take()
            && let Some(host) = &mut out[to]
        {
            host.extend(letters);
            host.sort_by(|a, b| a.x0.total_cmp(&b.x0));
            settle(host);
        }
    }
    out.into_iter().flatten().collect()
}

/// Signs without a width of their own stand right where the next letter begins, or a hair behind that: each goes after
/// the letter that was drawn just before it.
fn settle(row: &mut Row) {
    let still = |l: &Letter| l.x1 - l.x0 < 0.05 * l.size && (l.text.chars().all(mark) || l.text.starts_with("र्")) && !l.text.is_empty();
    let mut signs: Vec<usize> = row.iter().filter(|l| still(l)).filter_map(|l| l.glyphs.first().copied()).collect();
    signs.sort_unstable();
    for g in signs {
        let Some(at) = row.iter().position(|l| l.glyphs.first() == Some(&g)) else { continue };
        let before = g.checked_sub(1);
        if at > 0 && row[at - 1].glyphs.last().copied() == before {
            continue;
        }
        let Some(host) = row.iter().position(|l| l.glyphs.last().copied() == before) else { continue };
        if (row[host].x1 - row[at].x0).abs() < 0.4 * row[at].size {
            let sign = row.remove(at);
            row.insert(if at < host { host } else { host + 1 }, sign);
        }
    }
}

/// Parts a row into words, in the order they are read.
fn line(row: Row) -> Line {
    let size = usual(&row);
    let y = {
        let mut ys: Vec<f64> = row.iter().filter(|l| (l.size - size).abs() < 0.1 * size).map(|l| l.y).collect();
        ys.sort_by(f64::total_cmp);
        ys.get(ys.len() / 2).copied().unwrap_or(row[0].y)
    };
    let (x0, x1) = (from(&row), to(&row));
    // Letters set wide apart have no spaces for all their gaps.
    let spaced = {
        let gaps: Vec<f64> = row.windows(2).filter(|w| !blank(&w[0]) && !blank(&w[1])).map(|w| (w[1].x0 - w[0].x1) / size).collect();
        let mut sorted = gaps.clone();
        sorted.sort_by(f64::total_cmp);
        sorted.get(sorted.len() / 2).copied().filter(|_| sorted.len() > 3).unwrap_or(0.0).max(0.0)
    };
    let mut words: Vec<Word> = Vec::new();
    let mut now = Word::default();
    // Spaces that fill a cell up run on under the words of the next one: letters that were set one after the other
    // and touch are not parted by those.
    let under: HashSet<usize> = row.iter().enumerate().filter(|(_, l)| blank(l)).filter_map(|(i, l)| {
        let last = row[..i].iter().rev().find(|l| !blank(l))?;
        let next = row[i + 1..].iter().find(|l| !blank(l))?;
        let (a, b, own) = (*last.glyphs.last()?, *next.glyphs.first()?, *l.glyphs.first()?);
        (a + 1 == b && !(a..=b).contains(&own) && next.x0 - last.x1 < 0.12 * next.size).then_some(own)
    }).collect();
    for l in row {
        if blank(&l) {
            if l.glyphs.first().is_some_and(|g| under.contains(g)) {
                continue;
            }
            // One under a letter, as in lines that run the other way, parts nothing.
            if now.letters.last().is_some_and(|_| l.x1 < now.x1() + 0.2 * (l.x1 - l.x0)) {
                continue;
            }
            if !now.letters.is_empty() {
                words.push(std::mem::take(&mut now));
            }
            continue;
        }
        if let Some(last) = now.letters.last() {
            let gap = l.x0 - now.x1();
            let apart = gap > (0.16 + spaced) * l.size.max(0.6 * size);
            let between = |c: Option<char>| c.is_some_and(ideograph);
            let sign = l.text.chars().next().is_some_and(|c| !c.is_alphanumeric());
            let close = !apart && !sign && (between(last.text.chars().next_back()) || between(l.text.chars().next()));
            if apart || close {
                words.push(std::mem::take(&mut now));
                now.close = close;
            }
        }
        now.letters.push(l);
    }
    if !now.letters.is_empty() {
        words.push(now);
    }
    for w in &mut words {
        syllables(w);
    }
    let words = in_reading_order(words);
    Line { words, x0, x1, y, size }
}

/// Joins the parts of syllables that the file stores one by one, in the order they are said.
fn syllables(word: &mut Word) {
    if !word.letters.iter().any(|l| l.text.chars().any(syllabic) || l.text.chars().all(mark)) {
        return;
    }
    let mut out: Vec<Letter> = Vec::new();
    // Vowel signs that wait for the letter they are drawn before.
    let mut waiting = String::new();
    for l in std::mem::take(&mut word.letters) {
        let first = l.text.chars().next().unwrap_or(' ');
        // A sign that is drawn over itself for weight is one sign.
        if let Some(o) = out.last_mut().filter(|o| waiting.is_empty() && mark(first) && o.text.ends_with(&l.text)) {
            o.glyphs.extend(l.glyphs);
            continue;
        }
        let open = out.last().is_some_and(|o| !waiting.is_empty() || o.text.chars().next_back().is_some_and(halant));
        let over = out.last().is_some_and(|o| l.x0 < o.x1 - 0.02 * l.size);
        // The r on top, by itself or in one with signs that stand there too.
        let over = over || l.x1 - l.x0 < 0.05 * l.size;
        let reph = l.text.strip_prefix("र्").is_some_and(|rest| rest.chars().all(|c| mark(c) && !halant(c))) && (over || l.text.chars().count() > 2) && waiting.is_empty() && !open;
        if l.text.chars().count() == 1 && drawn_first(first) && !open {
            waiting = l.text.clone();
            out.push(Letter { text: String::new(), ..l });
            continue;
        }
        if out.last().is_none_or(|_| !open && !reph && !mark(first)) {
            out.push(l);
            continue;
        }
        if let Some(o) = out.last_mut() {
            if reph {
                o.text.insert_str(0, "र्");
                o.text.push_str(&l.text["र्".len()..]);
            } else {
                o.text.push_str(&l.text);
            }
            o.x0 = o.x0.min(l.x0);
            o.x1 = o.x1.max(l.x1);
            o.glyphs.extend(l.glyphs);
            if !waiting.is_empty() && !o.text.chars().next_back().is_some_and(halant) {
                let end = o.text.char_indices().find(|(i, c)| *i > 0 && mark(*c) && !halant(*c) && *c != '\u{93c}').map_or(o.text.len(), |(i, _)| i);
                o.text.insert_str(end, &std::mem::take(&mut waiting));
            }
        }
    }
    if let Some(o) = out.last_mut().filter(|_| !waiting.is_empty()) {
        o.text.push_str(&waiting);
    }
    word.letters = out;
}

/// Turns the parts of a line that read from right to left around.
fn in_reading_order(mut words: Vec<Word>) -> Vec<Word> {
    let back = |w: &Word| w.letters.iter().any(|l| l.text.chars().any(right_to_left));
    let count = words.iter().filter(|w| back(w)).count();
    if count == 0 {
        return words;
    }
    for w in words.iter_mut().filter(|w| back(w)) {
        // Numbers in it still run forward.
        w.letters.reverse();
        let digit = |l: &Letter| l.text.chars().all(|c| c.is_numeric());
        let mut i = 0;
        while i < w.letters.len() {
            let end = (i..w.letters.len()).find(|&j| !digit(&w.letters[j])).unwrap_or(w.letters.len());
            w.letters[i..end].reverse();
            i = end.max(i + 1);
        }
    }
    let mostly = count * 2 >= words.iter().filter(|w| w.text().chars().any(char::is_alphabetic)).count();
    // The runs against the line's own direction are turned.
    let mut i = 0;
    while i < words.len() {
        let letters = |w: &Word| w.text().chars().any(char::is_alphabetic);
        let against = |w: &Word| letters(w) && back(w) != mostly;
        if !against(&words[i]) {
            i += 1;
            continue;
        }
        let end = (i..words.len()).rfind(|&j| against(&words[j]) && words[i..=j].iter().all(|w| against(w) || !letters(w))).unwrap_or(i);
        words[i..=end].reverse();
        i = end + 1;
    }
    if mostly {
        words.reverse();
    }
    words
}

/// Whether a word is what an item of a list starts with.
fn bullet(text: &str, font: &str) -> bool {
    let signs = |c: char| matches!(c, '•' | '▪' | '◦' | '●' | '○' | '■' | '□' | '➢' | '➔' | '➤' | '➥' | '➡' | '►' | '▸' | '‣' | '✓' | '✔' | '❖' | '◆' | '◇' | '–' | '—' | '-' | '*' | '·' | '\u{f0b7}' | '\u{f0a7}' | '\u{f0d8}' | '\u{f0fc}' | '\u{f076}');
    let mut chars = text.chars();
    let (first, second) = (chars.next(), chars.next());
    if second.is_none() && first.is_some_and(|c| signs(c) || matches!(u32::from(c), 0xf020..=0xf0ff)) {
        return true;
    }
    let pictures = ["wingding", "symbol", "dingbat", "webding"].iter().any(|k| font.to_lowercase().contains(k));
    if pictures && second.is_none() {
        return true;
    }
    // "1.", "12)", "(a)", "iv.", "१.", "(क)".
    let inner = text.trim_start_matches('(').trim_end_matches(['.', ')', ':']);
    let n = inner.chars().count();
    let ended = text.ends_with(['.', ')']) || (text.ends_with('।'));
    let number = n > 0 && n <= 3 && inner.trim_end_matches('।').chars().all(char::is_numeric);
    let roman = n > 0 && n <= 5 && (inner.chars().all(|c| "ivx".contains(c)) || inner.chars().all(|c| "IVX".contains(c)));
    let letter = inner.graphemes(true).count() == 1 && inner.chars().all(char::is_alphabetic);
    ended && (number || roman || letter)
}

/// "(405) 680-3701" is a telephone's number and no point of a list.
fn dialled(sign: &str, next: &str) -> bool {
    sign.starts_with('(') && sign.chars().filter(char::is_ascii_digit).count() == 3 && next.chars().filter(char::is_ascii_digit).count() > 2 && next.starts_with(|c: char| c.is_ascii_digit())
}

fn led(line: &Line) -> bool {
    line.text().replace('\u{2026}', "...").replace(' ', "").contains("......")
}

/// Bold or not, the colour, and the kind of letters.
type Look = (bool, u32, Option<crate::encoding::Kind>);

fn key(trace: &Trace, line: &Line) -> Option<Look> {
    let mut keys = line.letters().map(|l| {
        let g = &trace.glyphs[l.glyphs[0]];
        (trace.fonts[g.font].font.face.bold || trace.shows[g.show].thick(), trace.shows[g.show].ink.rgb, trace.fonts[g.font].font.face.known())
    });
    let first = keys.next()?;
    keys.all(|k| k == first).then_some(first)
}

#[allow(clippy::too_many_lines)] // the reasons to end a paragraph, one after the other
fn blocks(trace: &Trace, mut lines: Vec<Line>, rules: &Rules, owners: &Owners, turn: (f64, f64)) -> Vec<Block> {
    lines.sort_by(|a, b| b.y.total_cmp(&a.y).then(a.x0.total_cmp(&b.x0)));
    let font = |l: &Letter| trace.fonts[trace.glyphs[l.glyphs[0]].font].font.face.family.clone();
    // A bullet or number is parted from what it stands before.
    let mut markers: HashMap<usize, Before> = HashMap::new();
    let mut gone: HashSet<usize> = HashSet::new();
    let alone = |l: &Line| l.words.len() == 1 && bullet(&l.words[0].text(), &font(&l.words[0].letters[0]));
    for i in 0..lines.len() {
        if !alone(&lines[i]) || gone.contains(&i) {
            continue;
        }
        let me = &lines[i];
        let next = (0..lines.len())
            .filter(|&j| j != i && (lines[j].y - me.y).abs() < 0.35 * lines[j].size && lines[j].x0 > me.x0)
            .min_by(|&a, &b| lines[a].x0.total_cmp(&lines[b].x0));
        if let Some(j) = next.filter(|&j| !dialled(&me.words[0].text(), &lines[j].words[0].text()) && lines[j].x0 - me.x1 < 4.5 * lines[j].size && !rules.parts(me.x1, lines[j].x0, me.y, me.size)) {
            markers.insert(j, (me.letters().flat_map(|l| l.glyphs.clone()).collect(), me.x0, me.words[0].text()));
            gone.insert(i);
        }
    }
    for (i, line) in lines.iter_mut().enumerate() {
        if gone.contains(&i) || markers.contains_key(&i) || line.words.len() < 2 {
            continue;
        }
        let (first, next) = (&line.words[0], &line.words[1]);
        if bullet(&first.text(), &font(&first.letters[0])) && !dialled(&first.text(), &next.text()) && !first.letters.iter().any(|l| l.text.chars().any(right_to_left)) && next.x0() > first.x1() {
            let first = line.words.remove(0);
            markers.insert(i, (first.letters.iter().flat_map(|l| l.glyphs.clone()).collect(), first.x0(), first.text()));
            line.x0 = line.words.iter().map(Word::x0).fold(f64::MAX, f64::min);
        }
    }
    let lines: Vec<(Line, Option<Before>)> =
        lines.into_iter().enumerate().filter(|(i, _)| !gone.contains(i)).map(|(i, l)| (l, markers.remove(&i))).collect();
    let owner: Vec<Option<Id>> = lines.iter().map(|(l, _)| owners.line(trace, l)).collect();
    let keys: Vec<Option<Look>> = lines.iter().map(|(l, _)| key(trace, l)).collect();
    let leads: Vec<Option<&Obj>> = lines.iter().map(|(l, _)| owners.leads(turn, l)).collect();
    // The next line down is as far again, so the space between them is the text's own.
    let regular = |now: &Line, next: &Line| {
        let down = now.y - next.y;
        lines.iter().any(|(l, _)| (l.x0 - next.x0).abs() < 2.0 && [next.y - l.y, l.y - now.y].iter().any(|d| (d - down).abs() < 0.05 * now.size) && (l.size - now.size).abs() < 0.05 * now.size)
    };
    // Those about as high as `of`; they are in order from the top.
    let level = |of: &Line| {
        let slack = 0.12 * of.size;
        let from = lines.partition_point(|(l, _)| l.y >= of.y + slack);
        let to = lines.partition_point(|(l, _)| l.y > of.y - slack);
        lines[from..to.max(from)].iter().map(|l| &l.0)
    };
    let numeric = |l: &Line| {
        let text = l.text();
        text.chars().any(|c| c.is_ascii_digit()) && !text.chars().any(char::is_alphabetic)
    };
    // Dates and amounts under each other are one each.
    let figure = |l: &Line| l.words.len() == 1 && l.text().chars().filter(char::is_ascii_digit).count() > 3;
    let columned = |of: &Line| lines.iter().map(|l| &l.0).filter(|l| numeric(l) && (l.x1 - of.x1).abs() < 1.0 && (l.size - of.size).abs() < 0.05 * of.size).filter_map(|l| l.text().trim().replace(',', "").parse::<f64>().ok()).collect::<Vec<_>>();
    let rows = |now: &Line, next: &Line| {
        // A line of dashes parts what stands over it from what stands under it.
        let dashes = |l: &Line| { let t = l.text(); t.len() > 9 && t.chars().all(|c| matches!(c, '-' | '=' | '_' | ' ')) };
        if figure(now) && figure(next) || dashes(now) != dashes(next) {
            return true;
        }
        // A number of a column beside the second line alone.
        let near = |l: &Line, of: &Line| numeric(l) && (l.x1 < of.x0 && of.x0 - l.x1 < 3.0 * of.size);
        if !level(now).any(|l| near(l, now))
            && let Some(side) = level(next).find(|l| near(l, next))
        {
            let all = columned(side);
            let steps = all.windows(2).filter(|w| (1.0..=10.0).contains(&(w[1] - w[0]))).count();
            if all.len() > 3 && steps * 2 < all.len() {
                return true;
            }
        }
        // The heads of columns, and the first row under them.
        let year = |l: &Line| l.text().trim().parse::<u32>().is_ok_and(|n| (1900..2100).contains(&n));
        let under = |a: &Line, b: &Line| (a.x1 - b.x1).abs() < 1.0 || (a.x0 - b.x0).abs() < 1.0;
        let first = |b: &Line| numeric(b) && !year(b) && lines.iter().any(|(l, _)| l.y < b.y - 0.8 * b.size && l.y > b.y - 3.0 * b.size && numeric(l) && !year(l) && under(l, b));
        if level(now).count() > 1 && level(next).any(|b| first(b) && level(now).any(|a| under(a, b) && !numeric(a) && a.words.len() < 5)) {
            return true;
        }
        // Names, with what they stand for beside them.
        let few = |l: &Line| l.words.len() < 5 && l.text().chars().any(|c| c.is_ascii_digit());
        let value = |of: &Line| level(of).filter(|l| l.x0 > now.x1.max(next.x1) && l.x0 - of.x1 < 12.0 * of.size).min_by(|a, b| a.x0.total_cmp(&b.x0));
        let name = |l: &Line| l.words.len() < 4 && !l.text().chars().any(|c| c.is_ascii_digit());
        if name(now) && name(next)
            && let (Some(a), Some(b)) = (value(now), value(next))
            && few(a) && few(b) && (a.x0 - b.x0).abs() < 1.0
        {
            return true;
        }
        let beside = |l: &Line| (l.x0 > now.x1.max(next.x1) || l.x1 < now.x0.min(next.x0)) && numeric(l);
        level(now).filter(|l| beside(l)).any(|a| {
            level(next).filter(|l| beside(l)).any(|b| {
                // Numbers that count the lines are no column.
                let counts = matches!((a.text().trim().parse::<i64>(), b.text().trim().parse::<i64>()), (Ok(a), Ok(b)) if (1..=5).contains(&(b - a)));
                ((a.x0 - b.x0).abs() < 1.0 || (a.x1 - b.x1).abs() < 1.0) && !counts
            })
        })
    };
    // The field of a form in the row of a line.
    let fields: Vec<Area> = trace.fields.iter().map(|a| page_box((turn.0, -turn.1), *a)).collect();
    let asks = |l: &Line| fields.iter().position(|f| f[3] - f[1] < 3.0 * l.size && l.y > f[1] - 0.2 * l.size && l.y < f[3] - 0.2 * l.size && (l.x1 - f[0]).abs().min((l.x0 - f[2]).abs()) < 15.0 * l.size);
    let mut used = vec![false; lines.len()];
    let mut groups: Vec<Vec<usize>> = Vec::new();
    for i in 0..lines.len() {
        if used[i] {
            continue;
        }
        used[i] = true;
        let mut group = vec![i];
        let mut lead: Option<f64> = None;
        loop {
            let now = &lines[group[group.len() - 1]].0;
            let edge = |f: fn(f64, f64) -> f64, of: fn(&Line) -> f64, from: f64| group.iter().map(|&k| of(&lines[k].0)).fold(from, f);
            let (left, right) = (edge(f64::min, |l| l.x0, f64::MAX), edge(f64::max, |l| l.x1, f64::MIN));
            let follows = |j: &usize| {
                let next = &lines[*j].0;
                let down = now.y - next.y;
                // The most that any of these can be apart; most lines of a page are out here.
                if used[*j] || down <= 0.7 * now.size || down > 3.2 * now.size || lines[*j].1.is_some() {
                    return false;
                }
                let same = owner[*j].is_some() && owner[*j] == owner[group[0]];
                // Lines set wide apart show that they go together by filling their column.
                let filled = group.len() > 1 || ((next.x1 - now.x1).abs() < 1.0 && now.words.len() > 3);
                let apart = if same { 2.6 } else if filled { 3.2 } else { 1.95 };
                let apart = if down > 1.95 * now.size && !same && lead.is_none() && !regular(now, next) { 1.95 } else { apart };
                if down > apart * now.size {
                    return false;
                }
                let over = now.x1.min(next.x1) - now.x0.max(next.x0);
                (next.size - now.size).abs() < 0.08 * now.size && over > 0.3 * (now.x1 - now.x0).min(next.x1 - next.x0)
                    && lead.is_none_or(|l| (down - l).abs() < 0.13 * now.size)
            };
            let next = (0..lines.len()).filter(follows).min_by(|&a, &b| lines[b].0.y.total_cmp(&lines[a].0.y));
            let Some(j) = next else { break };
            let next = &lines[j].0;
            let same = owner[j].is_some() && owner[j] == owner[group[0]];
            let told = owner[j].is_some() && owner[group[0]].is_some();
            if (told && !same) || rules.ends(now, next) || rules.steps(now, next) {
                break;
            }
            // Two rows of a table, by the numbers beside them.
            if !same && rows(now, next) {
                break;
            }
            // Each says what goes into the field beside it.
            if !same
                && let (Some(a), Some(b)) = (asks(now), asks(next))
                && a != b
            {
                break;
            }
            // Links to two places are two lines.
            if let (Some(a), Some(b)) = (leads[group[group.len() - 1]], leads[j])
                && a != b
            {
                break;
            }
            // A row of dots leads to a page number: each line of a list of contents is its own.
            if led(now) || led(next) {
                break;
            }
            // Something of another kind stands between them.
            let between = |l: &Line| l.y < now.y - 0.1 * now.size && l.y > next.y + 0.1 * now.size && l.x0 < right && l.x1 > left && l.size > 0.6 * now.size;
            if lines.iter().any(|(l, _)| between(l)) {
                break;
            }
            let size = now.size;
            let one = group.len() == 1;
            // The first line of a paragraph may start further in, or further out; the others start together.
            let body = if one { next.x0 } else { group[1..].iter().map(|&k| lines[k].0.x0).fold(f64::MAX, f64::min) };
            let centred = {
                let middle = |l: &Line| f64::midpoint(l.x0, l.x1);
                group.iter().all(|&k| (middle(&lines[k].0) - middle(next)).abs() < 0.12 * size) && (next.x0 - now.x0).abs() > 0.3 * size
            };
            let flush = group.iter().all(|&k| (lines[k].0.x1 - next.x1).abs() < 0.8) && (!one || (next.x0 - now.x0).abs() > 3.0);
            let backwards = next.words.iter().flat_map(|w| &w.letters).any(|l| l.text.chars().any(right_to_left));
            if !(centred || flush || backwards || same) {
                let shift = next.x0 - if one { now.x0 } else { body };
                let limit = if one { 4.5 * size } else { 0.6 * size };
                if shift > if one { 0.9 * size.max(if lines[group[0]].1.is_some() { 1.3 * size } else { 0.0 }) } else { 0.6 * size } || -shift > limit {
                    break;
                }
            }
            if let (Some(a), Some(b)) = (keys[group[group.len() - 1]], keys[j])
                && ((a.0, a.1) != (b.0, b.1) || (a.2 != b.2 && ((a.2.is_some() && b.2.is_some()) || [a.2, b.2].contains(&Some(crate::encoding::Kind::Mono))))) && !same
            {
                break;
            }
            // The first word below had room at the end of this line, so the line ended there on purpose.
            let mut ends: Vec<f64> = lines.iter().map(|(l, _)| l).filter(|l| (l.x0 - body).abs() < 2.0 && (l.size - size).abs() < 0.1 * size && (l.y - now.y).abs() < 30.0 * size).map(|l| l.x1).collect();
            ends.sort_by(|a, b| b.total_cmp(a));
            // One line that goes much further than all the others is not of this column.
            let far = if ends.len() < 7 { ends.first().copied() } else { ends.windows(2).find(|w| w[0] - w[1] < 1.5 * size).map(|w| w[0]) };
            let far = far.unwrap_or(right);
            let end = far.max(right).max(next.x1);
            let end = rules.around([now.x0, now.y - 0.2 * size, now.x1, now.y + 0.7 * size]).map_or(end, |c| end.min(c[2] - (body - c[0]).clamp(0.0, size)));
            let first = &next.words[0];
            let room = if centred { (end - left) - (now.x1 - now.x0) } else if backwards { now.x0 - left } else { end - now.x1 };
            let wide = if backwards && !first.letters.iter().any(|l| l.text.chars().any(right_to_left)) { room } else { first.x1() - first.x0() };
            let slack = if same { 1.5 } else { 0.4 };
            if !flush && room > wide + slack * size {
                break;
            }
            let ended = now.words.last().is_some_and(|w| w.text().ends_with(['.', ':', '!', '?', '।', ';']));
            // A new paragraph by its indent.
            if !one && !same && !centred && !flush && next.x0 - body > 0.6 * size && ended {
                break;
            }
            lead = Some(lead.map_or(now.y - next.y, |l| l));
            used[j] = true;
            group.push(j);
        }
        groups.push(group);
    }
    // In a stack of lines that each end on purpose, like an address, the longest only looks as if it went on.
    let beside = |a: usize, b: usize| {
        let (a, b) = (&lines[a].0, &lines[b].0);
        (a.x0 - b.x0).abs() < 1.0 && (a.size - b.size).abs() < 0.05 * a.size && a.y - b.y > 0.7 * a.size && a.y - b.y < 1.5 * a.size
    };
    let single: Vec<usize> = groups.iter().filter(|g| g.len() == 1 && owner[g[0]].is_none()).map(|g| g[0]).collect();
    let mut groups: Vec<Vec<usize>> = groups
        .into_iter()
        .flat_map(|g| {
            let (Some(&a), Some(&z)) = (g.first(), g.last()) else { return vec![g] };
            if g.len() != 2 || owner[a].is_some() || !beside(a, z) {
                return vec![g];
            }
            let above = single.iter().copied().find(|&s| beside(s, a));
            let below = single.iter().copied().find(|&s| beside(z, s));
            let more = above.is_some_and(|s| single.iter().any(|&t| beside(t, s))) || below.is_some_and(|s| single.iter().any(|&t| beside(s, t)));
            if (above.is_some() && below.is_some()) || more { vec![vec![a], vec![z]] } else { vec![g] }
        })
        .collect();
    groups.sort_by_key(|g| g[0]);
    // The words with a hyphen in them, wherever no line ends there.
    let said: HashSet<String> = lines
        .iter()
        .flat_map(|(l, _)| l.words.iter())
        .map(|w| w.text().trim_matches(|c: char| !c.is_alphanumeric()).to_lowercase())
        .filter(|w| w.contains(hyphen))
        .collect();
    let mut held: Vec<Option<(Line, Option<Before>)>> = lines.into_iter().map(Some).collect();
    let mut out: Vec<Block> = Vec::new();
    for group in groups {
        let mut marker = (Vec::new(), String::new());
        let mut own: Vec<Line> = Vec::new();
        for i in group {
            if let Some((line, before)) = held[i].take() {
                if let Some((glyphs, _, says)) = before {
                    marker.0.extend(glyphs);
                    marker.1.push_str(&says);
                }
                own.push(line);
            }
        }
        for one in unlisted(own) {
            out.push(block(one, std::mem::take(&mut marker), rules, turn, &said));
        }
    }
    widen(trace, &mut out, turn);
    for b in &mut out {
        for l in 1..b.lines.len() {
            // Chinese and Japanese go on in the next line without a space.
            let before = b.lines[l - 1].words.last().and_then(|w| w.text().chars().next_back());
            let after = b.lines[l].words[0].text().chars().next();
            let joins = before.is_some_and(|c| ideograph(c) || matches!(u32::from(c), 0x3000..=0x303f | 0xff00..=0xffef)) && after.is_some_and(ideograph);
            if joins && !ended(b, l - 1) {
                b.lines[l].words[0].close = true;
            }
        }
    }
    out
}

/// The glyphs of a bullet or number, where it starts and what it says.
type Before = (Vec<usize>, f64, String);

/// Lines that each say a whole thing are no paragraph, however close they stand.
fn unlisted(lines: Vec<Line>) -> Vec<Vec<Line>> {
    let n = lines.len();
    if n > 2 {
        let ends = |l: &Line| l.words.last().is_some_and(|w| w.text().trim_end_matches(['"', '”', ')']).ends_with(['.', ':', '!', '?', '।']));
        let starts = |l: &Line| l.words.first().and_then(|w| w.text().chars().next()).is_some_and(|c| c.is_uppercase() || c.is_numeric());
        let ended = lines[..n - 1].iter().filter(|l| ends(l)).count();
        #[allow(clippy::cast_possible_truncation)]
        let rights: HashSet<i64> = lines.iter().map(|l| l.x1.round() as i64).collect();
        if ended * 4 >= (n - 1) * 3 && lines.iter().all(starts) && rights.len() > n / 2 {
            return lines.into_iter().map(|l| vec![l]).collect();
        }
    }
    vec![lines]
}

/// What stands before a hyphen that belongs to the word.
const KEEP: [&str; 24] = [
    "non", "self", "well", "co", "semi", "multi", "anti", "post", "high", "low", "long", "short", "one", "two", "three", "first", "second", "peer",
    "to", "so", "cross", "half", "full", "ex",
];

fn block(mut lines: Vec<Line>, (marker, sign): (Vec<usize>, String), rules: &Rules, turn: (f64, f64), said: &HashSet<String>) -> Block {
    let n = lines.len();
    let size = lines[0].size;
    // Words that the end of a line cut, and words with a hyphen of their own that end one.
    for i in 0..n.saturating_sub(1) {
        let next = lines[i + 1].words[0].text();
        let lower = next.chars().next().is_some_and(char::is_lowercase);
        let Some(w) = lines[i].words.last_mut() else { continue };
        let text = w.text();
        if !text.ends_with(hyphen) || text.chars().filter(|c| c.is_alphabetic()).count() < 2 {
            continue;
        }
        let first = text.trim_end_matches(hyphen).trim_start_matches(|c: char| !c.is_alphanumeric()).to_lowercase();
        let last = next.trim_end_matches(|c: char| !c.is_alphanumeric()).to_lowercase();
        let own = said.contains(&format!("{first}-{last}")) || KEEP.contains(&first.rsplit('-').next().unwrap_or(&first));
        w.cut = lower && !own;
        let cut = w.cut;
        lines[i + 1].words[0].close |= !cut;
    }
    let rest = if n > 1 { &lines[1..] } else { &lines[..] };
    let mut left = rest.iter().map(|l| l.x0).fold(f64::MAX, f64::min);
    let right = lines.iter().map(|l| l.x1).fold(f64::MIN, f64::max);
    let back = {
        let all = lines.iter().flat_map(|l| &l.words);
        let count = |f: fn(char) -> bool| all.clone().filter(|w| w.text().chars().any(f)).count();
        count(right_to_left) * 2 > count(char::is_alphabetic)
    };
    #[allow(clippy::cast_precision_loss)]
    let lead = if n > 1 { (lines[0].y - lines[n - 1].y) / (n - 1) as f64 } else { 1.2 * size };
    let middle: Vec<f64> = lines.iter().map(|l| f64::midpoint(l.x0, l.x1)).collect();
    let spread = middle.iter().fold(f64::MIN, |a, b| a.max(*b)) - middle.iter().fold(f64::MAX, |a, b| a.min(*b));
    let ragged_right = lines[..n - 1].iter().map(|l| right - l.x1).fold(0.0, f64::max);
    // A sign at the end of a line may hang over the margin a little.
    let right = {
        let mut ends: Vec<f64> = lines[..n - 1].iter().map(|l| l.x1).collect();
        ends.sort_by(f64::total_cmp);
        let usual = ends.get(ends.len() / 2).copied().unwrap_or(right);
        let near = ends.iter().filter(|x| (**x - usual).abs() < 0.15 * size).count();
        if n > 6 && near * 5 >= (n - 1) * 4 && right - usual < 0.4 * size { usual } else { right }
    };
    let ragged_left = lines[usize::from(n > 1)..].iter().map(|l| l.x0 - left).fold(0.0, f64::max);
    let full = lines[..n - 1].iter().filter(|l| (right - l.x1).abs() < if n > 6 { 0.15 } else { 0.08 } * size && l.words.len() > 1).count();
    let cell = rules.around(lines.iter().map(|l| [l.x0, l.y - 0.2 * l.size, l.x1, l.y + 0.7 * l.size]).reduce(joined).unwrap_or([0.0; 4]));
    let mut align = if n > 2 && full * 5 >= (n - 1) * 4 && ragged_left < 1.0 && (n > 6 || stacked(&lines) == Stack::No) {
        Align::Both
    } else if n > 1 && spread < 1.5 && lines.iter().any(|l| right - l.x1 > 3.0) {
        Align::Center
    } else if n > 1 && ragged_left > 2.0 && ragged_right < 0.8 && right - lines[n - 1].x1 < 0.8 {
        Align::Right
    } else {
        Align::Left
    };
    if back && align == Align::Left {
        align = Align::Right;
    }
    if n == 1 && let Some(c) = cell {
        // One line in a cell stands where its cell puts it.
        let (before, after) = (lines[0].x0 - c[0], c[2] - lines[0].x1);
        if (before - after).abs() < 0.35 * size && before > 0.8 * size {
            align = Align::Center;
        } else if after < before && after < 1.2 * size && before > 2.0 * size {
            align = Align::Right;
        }
    }
    if matches!(align, Align::Right | Align::Center) {
        left = lines.iter().map(|l| l.x0).fold(f64::MAX, f64::min);
    }
    let kind = if !marker.is_empty() {
        Kind::Item
    } else if cell.is_some_and(|c| c[3] - c[1] < 40.0 * size) {
        Kind::Cell
    } else if n == 1 {
        Kind::Line
    } else {
        Kind::Paragraph
    };
    Block { kind, turn, lines, marker, sign, align, left, right, lead, back, cell, again: false }
}

/// Gives each block the room its column or cell has: lines that end early don't show how far they may go.
fn widen(trace: &Trace, blocks: &mut [Block], turn: (f64, f64)) {
    let frames: Vec<Area> = blocks.iter().map(Block::frame).collect();
    // With what stands before them.
    let marked: Vec<Area> = blocks
        .iter()
        .zip(&frames)
        .map(|(b, f)| b.marker.iter().map(|g| turned(turn, trace.glyphs[*g].m[4], trace.glyphs[*g].m[5]).0).fold(*f, |f, x| [f[0].min(x), f[1], f[2], f[3]]))
        .collect();
    let whole = page_box((turn.0, -turn.1), trace.page.area);
    let pictures: Vec<Area> = trace.drawn.iter().filter(|d| d.picture).map(|d| page_box((turn.0, -turn.1), d.area)).collect();
    // Words may come closer to a form's field than to other words.
    let fields = trace.fields.iter().map(|a| page_box((turn.0, -turn.1), *a)).map(|a| if a[2] - a[0] > 14.0 { [a[0] + 5.0, a[1], a[2] - 5.0, a[3]] } else { a });
    let pictures: Vec<Area> = pictures.into_iter().chain(fields).collect();
    // Two lines show too little by themselves: the first one ends where the full lines of the page do.
    let rights: Vec<f64> = blocks.iter().filter(|b| b.lines.len() > 1).flat_map(|b| b.lines[..b.lines.len() - 1].iter().map(|l| l.x1)).collect();
    for b in blocks.iter_mut().filter(|b| b.lines.len() == 2 && b.align == Align::Left && !b.back) {
        let (l, last) = (&b.lines[0], &b.lines[1]);
        let gaps: Vec<f64> = l.words.windows(2).map(|w| w[1].x0() - w[0].x1()).collect();
        #[allow(clippy::cast_precision_loss)]
        let wide = gaps.len() > 2 && gaps.iter().sum::<f64>() / gaps.len() as f64 > 0.36 * l.size;
        if wide && l.x1 > last.x1 && rights.iter().filter(|r| (**r - l.x1).abs() < 0.4).count() > 3 {
            b.align = Align::Both;
        }
    }
    // Only single lines tell nothing about how far they may go.
    let full = blocks.iter().any(|b| b.lines.len() > 1);
    let outer = (frames.iter().map(|f| f[0]).fold(f64::MAX, f64::min), frames.iter().map(|f| f[2]).fold(f64::MIN, f64::max));
    for i in 0..blocks.len() {
        let b = &blocks[i];
        let f = frames[i];
        let size = b.lines[0].size;
        let gap = 0.8 * size;
        // The next thing beside it.
        let beside = |o: &&Area| o[1] < f[3] - 0.1 * size && o[3] > f[1] + 0.1 * size;
        let others = || marked.iter().enumerate().filter(|(j, _)| *j != i).map(|(_, o)| o).chain(&pictures);
        let after = others().filter(beside).map(|o| o[0]).filter(|x| *x > f[2] - 0.2 * size).fold(whole[2], f64::min);
        let before = others().filter(beside).map(|o| o[2]).filter(|x| *x < f[0] + 0.2 * size).fold(whole[0], f64::max);
        let (mut from, mut to) = (before + gap, after - gap);
        if let Some(c) = b.cell {
            // As far from the line as the text is on its other side.
            let pad = (f[0] - c[0]).min(c[2] - f[2]).clamp(0.0, 0.8 * size);
            (from, to) = (from.max(c[0] + pad), to.min(c[2] - pad));
        } else {
            // Lines of its column say where that ends; one that has none goes to where the page's text does.
            let column = |j: &usize| *j != i && (frames[*j][0] - b.left).abs() < 1.5 && (blocks[*j].lines[0].size - size).abs() < 0.35 * size && blocks[*j].cell.is_none();
            // Centred lines stand in the middle of theirs.
            let centre = f64::midpoint(f[0], f[2]);
            let around = |j: &usize| b.align == Align::Center && (f64::midpoint(frames[*j][0], frames[*j][2]) - centre).abs() < 1.5 && blocks[*j].cell.is_none();
            let mut reach = (0..blocks.len()).filter(|j| column(j) || around(j)).map(|j| frames[j][2]).fold(f[2], f64::max);
            if b.align == Align::Center && (f64::midpoint(outer.0, outer.1) - centre).abs() < 1.5 {
                reach = reach.max(outer.1);
            }
            let one = blocks[i].lines.len() == 1 || (b.align == Align::Left && !b.back && b.marker.is_empty() && stacked(&b.lines) > Stack::No);
            let alone = one && reach - b.left < 0.35 * (outer.1 - outer.0);
            // Nothing on the page goes further: then as far as its margin on the other side.
            let quarter = turn.0.abs() < 0.01 || turn.1.abs() < 0.01;
            let margin = if quarter { whole[2] - (b.left - whole[0]).min(72.0).max(0.03 * (whole[2] - whole[0])) } else { f[2] + 2.0 * (f[2] - f[0]) };
            to = to.min(if one && (reach <= f[2] + 0.5 || !full) { margin.max(f[2]) } else if alone { outer.1 } else { reach });
            from = from.max(outer.0);
            // A line in the middle of the text's width is set there.
            let middle = f64::midpoint(outer.0, outer.1);
            let single = b.lines.len() == 1 && b.align == Align::Left && !b.back && b.marker.is_empty();
            let slack = (0.25 * size).max(1.0);
            // The same words again elsewhere tell nothing about where they are set.
            let other = |j: usize| j != i && blocks[j].cell.is_none() && !((frames[j][0] - f[0]).abs() < 1.0 && (frames[j][2] - f[2]).abs() < 1.0);
            let shares = |at: fn(&Area) -> f64| (0..blocks.len()).filter(|j| other(*j) && (at(&frames[*j]) - at(&f)).abs() < 1.0).count();
            // It starts where the text of its column does.
            let headed = (0..blocks.len()).any(|j| j != i && blocks[j].lines.len() > 1 && blocks[j].align != Align::Center && (blocks[j].left - f[0]).abs() < 1.0);
            let begins = (0..blocks.len()).any(|j| j != i && blocks[j].cell.is_none() && (frames[j][0] - f[0]).abs() < 1.0);
            let (lefts, rights, centres) = (shares(|a| a[0]), shares(|a| a[2]), shares(|a| f64::midpoint(a[0], a[2])));
            let set_right = (0..blocks.len()).filter(|j| *j != i && blocks[*j].align == Align::Right && (blocks[*j].right - f[2]).abs() < slack).count();
            if single && !headed && f[0] > outer.0 + 1.5 * size && ((f64::midpoint(f[0], f[2]) - middle).abs() < 0.12 * size.max(10.0) || (centres > 1 && lefts == 0 && rights == 0)) {
                blocks[i].align = Align::Center;
                to = to.max(outer.1.min(after - gap));
            } else if single && !headed && !begins && ((set_right > 1 && f[0] > outer.0 + 0.5) || ((f[2] - outer.1).abs() < slack && f[0] - outer.0 > 0.5 * (outer.1 - outer.0))) {
                // At the right margin, and nothing else begins where it does.
                blocks[i].align = Align::Right;
                to = f[2];
            }
        }
        let b = &mut blocks[i];
        if b.align != Align::Both {
            match b.align {
                Align::Right => b.left = from.min(b.left),
                Align::Center => {
                    let middle = f64::midpoint(f[0], f[2]);
                    let half = (middle - from).min(to - middle).max((f[2] - f[0]) / 2.0);
                    (b.left, b.right) = (middle - half, middle + half);
                }
                _ => b.right = to.max(b.right),
            }
        }
    }
}

/// The place of `letter` on the page, for something drawn onto it.
#[must_use]
pub fn letter_box(block: &Block, letter: &Letter) -> Area {
    page_box(block.turn, [letter.x0, letter.y - 0.25 * letter.size, letter.x1, letter.y + 0.8 * letter.size])
}

/// A point of a letter's own square on the page.
#[must_use]
pub fn on_page(trace: &Trace, glyph: usize) -> (f64, f64) {
    at(trace.glyphs[glyph].m, 0.0, 0.0)
}
